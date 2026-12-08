#!/usr/bin/env node

import fs from 'node:fs';
import path from 'node:path';
import { pathToFileURL } from 'node:url';

function walkFiles(dir, exts, out = []) {
  if (!fs.existsSync(dir)) return out;
  for (const entry of fs.readdirSync(dir, { withFileTypes: true })) {
    const full = path.join(dir, entry.name);
    if (entry.isDirectory()) {
      walkFiles(full, exts, out);
    } else if (exts.some((ext) => entry.name.endsWith(ext))) {
      out.push(full);
    }
  }
  return out;
}

function lineNumberAt(text, index) {
  let line = 1;
  for (let i = 0; i < index; i++) {
    if (text.charCodeAt(i) === 10) line++;
  }
  return line;
}

function stripCppCommentsAndStrings(src) {
  let out = '';
  let i = 0;
  while (i < src.length) {
    const ch = src[i];
    const next = src[i + 1];
    if (ch === '/' && next === '/') {
      while (i < src.length && src[i] !== '\n') {
        out += ' ';
        i++;
      }
      continue;
    }
    if (ch === '/' && next === '*') {
      out += '  ';
      i += 2;
      while (i < src.length && !(src[i] === '*' && src[i + 1] === '/')) {
        out += src[i] === '\n' ? '\n' : ' ';
        i++;
      }
      if (i < src.length) {
        out += '  ';
        i += 2;
      }
      continue;
    }
    if (ch === '"' || ch === "'") {
      const quote = ch;
      out += ' ';
      i++;
      while (i < src.length && src[i] !== quote) {
        if (src[i] === '\\' && i + 1 < src.length) {
          out += src[i + 1] === '\n' ? '\n' : '  ';
          i += 2;
          continue;
        }
        out += src[i] === '\n' ? '\n' : ' ';
        i++;
      }
      if (i < src.length) {
        out += ' ';
        i++;
      }
      continue;
    }
    out += ch;
    i++;
  }
  return out;
}

/**
 * Checks a single file's content against applicable boundary rules.
 * @param {string} relPath Repo-relative POSIX path (forward slashes).
 * @param {string} content File text.
 * @returns {Array<{file: string, line: number, rule: string, message: string}>}
 */
export function checkFileBoundaries(relPath, content) {
  const violations = [];
  const normalizedPath = relPath.replace(/\\/g, '/');
  const scrubbed = stripCppCommentsAndStrings(content);

  // Rule 1: ElectronBrowserContext header must remain free of V8/gin headers and types
  // (excluding upstream forward-declared gin::Arguments* callback parameters).
  if (normalizedPath === 'shell/browser/electron_browser_context.h') {
    const v8OrGinRe = /(?:#\s*include\s*["<](?:v8|gin)\/|\bv8::|\bgin::(?!Arguments\b))/g;
    let m;
    while ((m = v8OrGinRe.exec(content)) !== null) {
      violations.push({
        file: normalizedPath,
        line: lineNumberAt(content, m.index),
        rule: 'no-v8-in-browser-context-header',
        message: 'shell/browser/electron_browser_context.h must not depend on v8/gin headers or types.'
      });
    }
  }

  // Rule 2: No JavascriptEnvironment::GetIsolate() inside C++ destructors.
  if (
    normalizedPath.startsWith('shell/') &&
    (normalizedPath.endsWith('.cc') || normalizedPath.endsWith('.mm') || normalizedPath.endsWith('.h'))
  ) {
    const dtorRe = /~\w+\s*\([^)]*\)\s*(?:noexcept\s*)?\{/g;
    let m;
    while ((m = dtorRe.exec(scrubbed)) !== null) {
      let depth = 1;
      let idx = m.index + m[0].length;
      while (idx < scrubbed.length && depth > 0) {
        if (scrubbed[idx] === '{') depth++;
        else if (scrubbed[idx] === '}') depth--;
        idx++;
      }
      const bodyStart = m.index + m[0].length;
      const body = scrubbed.slice(bodyStart, Math.max(bodyStart, idx - 1));
      const isoIdx = body.indexOf('JavascriptEnvironment::GetIsolate');
      if (isoIdx !== -1) {
        violations.push({
          file: normalizedPath,
          line: lineNumberAt(content, bodyStart + isoIdx),
          rule: 'no-get-isolate-in-destructor',
          message:
            'Never call JavascriptEnvironment::GetIsolate() inside a destructor; track isolate with PerIsolateData::DisposeObserver.'
        });
      }
    }
  }

  // Rule 3: gin::Wrappable session sub-APIs must hold WeakPtr<ElectronBrowserContext>.
  if (/^shell\/browser\/api\/electron_api_session_[^/]+\.h$/.test(normalizedPath)) {
    if (content.includes('gin::Wrappable<')) {
      const rawCtxRe = /\braw_ptr<ElectronBrowserContext>/g;
      let m;
      while ((m = rawCtxRe.exec(scrubbed)) !== null) {
        violations.push({
          file: normalizedPath,
          line: lineNumberAt(content, m.index),
          rule: 'no-raw-ptr-context-in-session-api',
          message:
            'gin::Wrappable session API objects must hold base::WeakPtr<ElectronBrowserContext>, not raw_ptr<ElectronBrowserContext>.'
        });
      }
    }
  }

  // Rule 4: Frame-scoped mojom::*Driver implementations must not use single-shot receiver_.Bind(.
  if (
    normalizedPath.startsWith('shell/browser/') &&
    (normalizedPath.endsWith('.cc') || normalizedPath.endsWith('.h')) &&
    /mojom::[A-Za-z0-9_]*Driver\b/.test(content)
  ) {
    const bindRe = /\breceiver_\.Bind\s*\(/g;
    let m;
    while ((m = bindRe.exec(scrubbed)) !== null) {
      const windowStart = Math.max(0, m.index - 200);
      const preceding = scrubbed.slice(windowStart, m.index);
      if (!preceding.includes('receiver_.reset(')) {
        violations.push({
          file: normalizedPath,
          line: lineNumberAt(content, m.index),
          rule: 'no-single-shot-driver-bind',
          message:
            'Frame-scoped mojom::*Driver must use mojo::AssociatedReceiverSet or call receiver_.reset() before receiver_.Bind().'
        });
      }
    }
  }

  // Rule 5: Passwords backend must use Chromium PasswordStore/LoginDatabase, not custom JSON persistence.
  if (normalizedPath.startsWith('shell/browser/passwords/')) {
    const idxJsonName = content.indexOf('CherryPasswords.json');
    if (idxJsonName !== -1) {
      violations.push({
        file: normalizedPath,
        line: lineNumberAt(content, idxJsonName),
        rule: 'no-custom-password-store-persistence',
        message:
          'Found banned custom password persistence token "CherryPasswords.json"; use Chromium LoginDatabase/PasswordStoreBuiltInBackend.'
      });
    }
    const bannedPatterns = ['ImportantFileWriter', 'JSONWriter', 'JSONReader'];
    for (const token of bannedPatterns) {
      const idx = scrubbed.indexOf(token);
      if (idx !== -1) {
        violations.push({
          file: normalizedPath,
          line: lineNumberAt(content, idx),
          rule: 'no-custom-password-store-persistence',
          message: `Found banned custom password persistence token "${token}"; use Chromium LoginDatabase/PasswordStoreBuiltInBackend.`
        });
      }
    }
  }

  // Rule 6: Renderer must never enable SetIsPseudoPartitioned(true).
  if (normalizedPath.startsWith('shell/renderer/')) {
    const idx = scrubbed.indexOf('SetIsPseudoPartitioned(true)');
    if (idx !== -1) {
      violations.push({
        file: normalizedPath,
        line: lineNumberAt(content, idx),
        rule: 'no-pseudo-partitioned-visited-link',
        message:
          'SetIsPseudoPartitioned(true) bypasses partitioned :visited history; delegate partitioning to VisitedLinkReader.'
      });
    }
  }

  // Rule 7: Never gate security_state::DANGEROUS checks on SchemeIsCryptographic().
  if (
    normalizedPath.startsWith('shell/browser/passwords/') ||
    normalizedPath === 'shell/browser/api/electron_api_web_contents.cc'
  ) {
    const bypassRe =
      /SchemeIsCryptographic\s*\(\s*\)[\s\S]{0,160}security_state::DANGEROUS|security_state::DANGEROUS[\s\S]{0,160}SchemeIsCryptographic\s*\(\s*\)/g;
    let m;
    while ((m = bypassRe.exec(scrubbed)) !== null) {
      violations.push({
        file: normalizedPath,
        line: lineNumberAt(content, m.index),
        rule: 'no-dangerous-http-bypass',
        message: 'security_state::DANGEROUS must block autofill across all schemes including http://localhost.'
      });
    }
  }

  // Rule 8: Balanced preprocessor #if / #endif blocks in files mentioning ENABLE_CHERRY_BROWSER_APIS.
  if (content.includes('ENABLE_CHERRY_BROWSER_APIS')) {
    const lines = content.split('\n');
    const stack = [];
    for (let i = 0; i < lines.length; i++) {
      const trimmed = lines[i].trim();
      if (/^#\s*(if|ifdef|ifndef)\b/.test(trimmed)) {
        stack.push({ line: i + 1, text: trimmed });
      } else if (/^#\s*endif\b/.test(trimmed)) {
        if (stack.length === 0) {
          violations.push({
            file: normalizedPath,
            line: i + 1,
            rule: 'balanced-cherry-buildflag-guards',
            message: 'Unmatched #endif preprocessor directive.'
          });
        } else {
          stack.pop();
        }
      }
    }
    for (const unclosed of stack) {
      violations.push({
        file: normalizedPath,
        line: unclosed.line,
        rule: 'balanced-cherry-buildflag-guards',
        message: `Unclosed preprocessor directive: ${unclosed.text}`
      });
    }
  }

  // Rule 9: Extension host must delegate activeTab grants/revocations to Chromium ActiveTabPermissionGranter.
  if (
    normalizedPath.startsWith('shell/browser/extensions/') &&
    (normalizedPath.endsWith('.cc') || normalizedPath.endsWith('.h') || normalizedPath.endsWith('.mm'))
  ) {
    const manualPermRe = /\b(?:Update|Clear)TabSpecificPermissions\s*\(/g;
    let m;
    while ((m = manualPermRe.exec(scrubbed)) !== null) {
      violations.push({
        file: normalizedPath,
        line: lineNumberAt(content, m.index),
        rule: 'no-manual-tab-specific-permissions',
        message: 'Delegate activeTab permission grant/revocation to Chromium extensions::ActiveTabPermissionGranter.'
      });
    }
  }

  // Rule 10: Every unzip::Unzip() call in shell/ must pass bounded filter & progress callbacks instead of DoNothing.
  if (
    normalizedPath.startsWith('shell/') &&
    (normalizedPath.endsWith('.cc') || normalizedPath.endsWith('.h') || normalizedPath.endsWith('.mm'))
  ) {
    const unzipRe = /\bunzip::Unzip\s*\(/g;
    let m;
    while ((m = unzipRe.exec(scrubbed)) !== null) {
      let depth = 1;
      let idx = m.index + m[0].length;
      while (idx < scrubbed.length && depth > 0) {
        if (scrubbed[idx] === '(') depth++;
        else if (scrubbed[idx] === ')') depth--;
        idx++;
      }
      const callArgs = scrubbed.slice(m.index + m[0].length, Math.max(m.index + m[0].length, idx - 1));
      if (/\bbase::DoNothing\b/.test(callArgs)) {
        violations.push({
          file: normalizedPath,
          line: lineNumberAt(content, m.index),
          rule: 'no-unbounded-unzip',
          message:
            'unzip::Unzip() calls in shell/ must supply bounded filter and byte-progress callbacks, not base::DoNothing().'
        });
      }
    }
  }

  // Rule 11: Storage in Chromium-backed services (passwords, history) must delegate SQLite to Chromium services.
  if (
    normalizedPath.startsWith('shell/browser/passwords/') ||
    normalizedPath.startsWith('shell/browser/history/') ||
    /^shell\/browser\/api\/electron_api_session_(?:history|passwords)\.(h|cc)$/.test(normalizedPath)
  ) {
    const rawSqlRe = /\bsql::Database\b|\bsqlite3_/g;
    let m;
    while ((m = rawSqlRe.exec(scrubbed)) !== null) {
      violations.push({
        file: normalizedPath,
        line: lineNumberAt(content, m.index),
        rule: 'no-direct-sqlite-in-chromium-backed-services',
        message:
          'Delegate SQLite persistence to Chromium HistoryService / PasswordStore rather than direct sql::Database or sqlite3 calls.'
      });
    }
  }

  return violations;
}

export function lintRepository(rootDir) {
  const shellDir = path.join(rootDir, 'shell');
  const files = walkFiles(shellDir, ['.h', '.cc', '.mm', '.mojom']);
  const allViolations = [];
  for (const fullPath of files) {
    const relPath = path.relative(rootDir, fullPath).replace(/\\/g, '/');
    const content = fs.readFileSync(fullPath, 'utf8');
    allViolations.push(...checkFileBoundaries(relPath, content));
  }
  return allViolations;
}

if (process.argv[1] && import.meta.url === pathToFileURL(path.resolve(process.argv[1])).href) {
  const rootDir = process.cwd();
  const violations = lintRepository(rootDir);
  if (violations.length > 0) {
    for (const v of violations) {
      console.error(`${v.file}:${v.line}: [${v.rule}] ${v.message}`);
    }
    process.exit(1);
  }
  console.log('Cherry Electron boundary checks passed.');
}
