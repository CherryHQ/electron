#!/usr/bin/env node
/**
 * Detects breaking API changes across Cherry Browser API surfaces in two
 * electron-api.json snapshots and enforces a SemVer major bump when present.
 *
 * Usage:
 *   node script/check-browser-api-breaking-changes.mjs <base-api.json> <head-api.json> [--base-version <v>] [--head-version <v>]
 */

import * as fs from 'node:fs';
import * as path from 'node:path';

const CHERRY_CLASS_SURFACES = new Map([
  [
    'WebContents',
    {
      methods: ['getSecurityState', 'showCertificateViewer', 'download', 'fillSavedCredential'],
      events: ['security-state-changed', 'password-save-prompt', 'autofill-suggestions'],
      properties: []
    }
  ],
  [
    'Session',
    {
      methods: ['setNavigationSafetyHandler', 'setDownloadPolicyHandler'],
      events: [],
      properties: ['downloads', 'history', 'passwords']
    }
  ],
  [
    'DownloadItem',
    {
      methods: [
        'getGuid',
        'getDangerType',
        'getInsecureDownloadStatus',
        'getHash',
        'getOriginalUrl',
        'getTargetDisposition'
      ],
      events: [],
      properties: []
    }
  ],
  ['SessionDownloads', { methods: ['getAll', 'getByGuid'], events: [], properties: [] }],
  [
    'SessionHistory',
    {
      methods: ['enable', 'query', 'autocomplete', 'getVisits', 'addUrl', 'deleteUrl', 'deleteRange', 'deleteAll'],
      events: ['visited', 'visit-removed'],
      properties: []
    }
  ],
  [
    'SessionPasswords',
    {
      methods: ['enable', 'listSummaries', 'getSecret', 'save', 'remove', 'importEntries', 'generatePassword'],
      events: [],
      properties: []
    }
  ],
  [
    'Extensions',
    {
      methods: [
        'installCrx',
        'setExtensionEnabled',
        'isExtensionEnabled',
        'getPermissions',
        'setBrowserDelegate',
        'registerTab',
        'unregisterTab',
        'getActionState',
        'triggerAction'
      ],
      events: [],
      properties: []
    }
  ]
]);

const CHERRY_STRUCTURES = new Set([
  'SecurityState',
  'NavigationSafetyDetails',
  'NavigationSafetyDecision',
  'DownloadPolicyDetails',
  'DownloadPolicyDecision',
  'WebContentsDownloadOptions',
  'HistoryItem',
  'HistoryVisit',
  'ExtensionActionState',
  'ExtensionTabMeta',
  'ExtensionBrowserDelegate',
  'ExtensionPermissions',
  'CredentialSummary',
  'CredentialSecret',
  'PasswordSavePrompt',
  'AutofillSuggestionRequest',
  'FillCredentialResult'
]);

function parseArgs(argv) {
  const positional = [];
  let baseVersion = null;
  let headVersion = null;
  for (let i = 0; i < argv.length; i++) {
    const arg = argv[i];
    if (arg === '--base-version') {
      baseVersion = argv[++i] ?? null;
    } else if (arg === '--head-version') {
      headVersion = argv[++i] ?? null;
    } else {
      positional.push(arg);
    }
  }
  return { basePath: positional[0], headPath: positional[1], baseVersion, headVersion };
}

function majorOf(version) {
  if (!version) return null;
  const m = /^(\d+)\.\d+\.\d+/.exec(version.trim());
  return m ? Number(m[1]) : null;
}

function normalizeType(typeValue) {
  if (typeof typeValue === 'string') return typeValue;
  if (Array.isArray(typeValue)) return typeValue.map(normalizeType).sort().join(' | ');
  if (typeValue && typeof typeValue === 'object') {
    if (Array.isArray(typeValue.type)) return typeValue.type.map(normalizeType).sort().join(' | ');
    if (typeValue.type) return String(typeValue.type);
    if (typeValue.typeName) return String(typeValue.typeName);
  }
  return 'unknown';
}

function checkParameters(label, baseParams = [], headParams = [], breaking) {
  const headByName = new Map(headParams.map((p) => [p.name, p]));
  for (const bp of baseParams) {
    const hp = headByName.get(bp.name);
    if (!hp) {
      breaking.push(`${label}: parameter '${bp.name}' was removed`);
      continue;
    }
    if (bp.required === false && hp.required !== false) {
      breaking.push(`${label}: optional parameter '${bp.name}' became required`);
    }
    const bt = normalizeType(bp);
    const ht = normalizeType(hp);
    if (bt !== ht) {
      breaking.push(`${label}: parameter '${bp.name}' type changed (${bt} -> ${ht})`);
    }
  }
  const baseNames = new Set(baseParams.map((p) => p.name));
  for (const hp of headParams) {
    if (!baseNames.has(hp.name) && hp.required !== false) {
      breaking.push(`${label}: new required parameter '${hp.name}' added`);
    }
  }
}

export function diffCherryBrowserApis(baseEntries, headEntries) {
  const breaking = [];
  const baseByName = new Map(baseEntries.map((e) => [e.name, e]));
  const headByName = new Map(headEntries.map((e) => [e.name, e]));

  for (const [className, surface] of CHERRY_CLASS_SURFACES) {
    const baseClass = baseByName.get(className);
    if (!baseClass) continue;
    const headClass = headByName.get(className);
    if (!headClass) {
      breaking.push(`Class '${className}' was removed`);
      continue;
    }

    const baseMethods = new Map((baseClass.instanceMethods ?? []).map((m) => [m.name, m]));
    const headMethods = new Map((headClass.instanceMethods ?? []).map((m) => [m.name, m]));
    for (const methodName of surface.methods) {
      const bm = baseMethods.get(methodName);
      if (!bm) continue;
      const hm = headMethods.get(methodName);
      if (!hm) {
        breaking.push(`${className}.${methodName}() was removed`);
        continue;
      }
      checkParameters(`${className}.${methodName}()`, bm.parameters, hm.parameters, breaking);
      const br = normalizeType(bm.returns);
      const hr = normalizeType(hm.returns);
      if (br !== hr) {
        breaking.push(`${className}.${methodName}() return type changed (${br} -> ${hr})`);
      }
    }

    const baseProps = new Map((baseClass.instanceProperties ?? []).map((p) => [p.name, p]));
    const headProps = new Map((headClass.instanceProperties ?? []).map((p) => [p.name, p]));
    for (const propName of surface.properties) {
      const bp = baseProps.get(propName);
      if (!bp) continue;
      const hp = headProps.get(propName);
      if (!hp) {
        breaking.push(`${className}.${propName} property was removed`);
        continue;
      }
      const bt = normalizeType(bp);
      const ht = normalizeType(hp);
      if (bt !== ht) {
        breaking.push(`${className}.${propName} type changed (${bt} -> ${ht})`);
      }
    }

    const baseEvents = new Map((baseClass.instanceEvents ?? []).map((e) => [e.name, e]));
    const headEvents = new Map((headClass.instanceEvents ?? []).map((e) => [e.name, e]));
    for (const eventName of surface.events) {
      const be = baseEvents.get(eventName);
      if (!be) continue;
      const he = headEvents.get(eventName);
      if (!he) {
        breaking.push(`${className} event '${eventName}' was removed`);
        continue;
      }
      checkParameters(`${className}['${eventName}']`, be.returns, he.returns, breaking);
    }
  }

  for (const structName of CHERRY_STRUCTURES) {
    const bs = baseByName.get(structName);
    if (!bs) continue;
    const hs = headByName.get(structName);
    if (!hs) {
      breaking.push(`Structure '${structName}' was removed`);
      continue;
    }
    const headProps = new Map((hs.properties ?? []).map((p) => [p.name, p]));
    for (const bp of bs.properties ?? []) {
      const hp = headProps.get(bp.name);
      if (!hp) {
        breaking.push(`${structName}.${bp.name} was removed`);
        continue;
      }
      const bt = normalizeType(bp);
      const ht = normalizeType(hp);
      if (bt !== ht) {
        breaking.push(`${structName}.${bp.name} type changed (${bt} -> ${ht})`);
      }
    }
  }

  return breaking;
}

if (import.meta.url === `file://${process.argv[1]}` || process.argv[1]?.endsWith('check-browser-api-breaking-changes.mjs')) {
  const { basePath, headPath, baseVersion, headVersion } = parseArgs(process.argv.slice(2));
  if (!basePath || !headPath) {
    console.error(
      'Usage: node script/check-browser-api-breaking-changes.mjs <base-api.json> <head-api.json> [--base-version <v>] [--head-version <v>]'
    );
    process.exit(2);
  }

  const baseEntries = JSON.parse(fs.readFileSync(path.resolve(basePath), 'utf8'));
  const headEntries = JSON.parse(fs.readFileSync(path.resolve(headPath), 'utf8'));
  const breaking = diffCherryBrowserApis(baseEntries, headEntries);

  if (breaking.length === 0) {
    console.log('No breaking changes detected in Cherry Browser APIs.');
    process.exit(0);
  }

  const baseMajor = majorOf(baseVersion);
  const headMajor = majorOf(headVersion);
  if (baseMajor !== null && headMajor !== null && headMajor > baseMajor) {
    console.log(`Breaking changes acknowledged by major bump (${baseVersion} -> ${headVersion}):`);
    for (const item of breaking) console.log(`  - ${item}`);
    process.exit(0);
  }

  console.error('Breaking changes detected in Cherry Browser APIs without a SemVer major version bump:');
  for (const item of breaking) console.error(`  - ${item}`);
  process.exit(1);
}
