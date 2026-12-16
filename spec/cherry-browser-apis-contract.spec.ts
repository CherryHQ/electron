import { BrowserWindow, session } from 'electron/main';

import { afterEach, describe, expect, it } from 'vitest';

import * as fs from 'node:fs';
import * as http from 'node:http';
import * as os from 'node:os';
import * as path from 'node:path';

import { closeAllWindows } from './lib/window-helpers.ts';

describe('cherry browser APIs contract (Phase 1 & Phase 2)', () => {
  afterEach(async () => {
    await closeAllWindows();
  });

  it('exposes the cherry-browser-api SemVer contract version', () => {
    const version = process.versions['cherry-browser-api'];
    expect(version).toMatch(/^\d+\.\d+\.\d+$/);
    const [major, minor] = (version ?? '0.0.0').split('.').map(Number);
    expect(major).toBe(1);
    expect(minor).toBeGreaterThanOrEqual(1);
  });

  it('matches electron-api.json surface definitions when generated', () => {
    const apiJsonPath = path.resolve(import.meta.dirname, '../electron-api.json');
    if (!fs.existsSync(apiJsonPath)) return;

    const apiEntries = JSON.parse(fs.readFileSync(apiJsonPath, 'utf8')) as Array<{
      name: string;
      instanceMethods?: Array<{ name: string }>;
      instanceProperties?: Array<{ name: string }>;
      instanceEvents?: Array<{ name: string }>;
    }>;

    const byName = new Map(apiEntries.map((entry) => [entry.name, entry]));
    const webContentsEntry = byName.get('WebContents');
    const sessionEntry = byName.get('Session');
    const downloadItemEntry = byName.get('DownloadItem');
    const sessionDownloadsEntry = byName.get('SessionDownloads');
    const sessionHistoryEntry = byName.get('SessionHistory');

    expect(webContentsEntry?.instanceMethods?.map((m) => m.name)).toEqual(
      expect.arrayContaining(['getSecurityState', 'showCertificateViewer', 'download', 'fillSavedCredential'])
    );
    expect(webContentsEntry?.instanceEvents?.map((e) => e.name)).toEqual(
      expect.arrayContaining(['security-state-changed', 'password-save-prompt', 'autofill-suggestions'])
    );
    expect(sessionEntry?.instanceMethods?.map((m) => m.name)).toEqual(
      expect.arrayContaining(['setNavigationSafetyHandler', 'setDownloadPolicyHandler'])
    );
    expect(sessionEntry?.instanceProperties?.map((p) => p.name)).toEqual(
      expect.arrayContaining(['downloads', 'history', 'passwords'])
    );
    expect(downloadItemEntry?.instanceMethods?.map((m) => m.name)).toEqual(
      expect.arrayContaining([
        'getGuid',
        'getDangerType',
        'getInsecureDownloadStatus',
        'getHash',
        'getOriginalUrl',
        'getTargetDisposition'
      ])
    );
    expect(sessionDownloadsEntry?.instanceMethods?.map((m) => m.name)).toEqual(
      expect.arrayContaining(['getAll', 'getByGuid'])
    );
    expect(sessionHistoryEntry?.instanceMethods?.map((m) => m.name)).toEqual(
      expect.arrayContaining([
        'enable',
        'query',
        'autocomplete',
        'getVisits',
        'addUrl',
        'deleteUrl',
        'deleteRange',
        'deleteAll'
      ])
    );
    expect(sessionHistoryEntry?.instanceEvents?.map((e) => e.name)).toEqual(
      expect.arrayContaining(['visited', 'visit-removed'])
    );
    const extensionsEntry = byName.get('Extensions');
    expect(extensionsEntry?.instanceMethods?.map((m) => m.name)).toEqual(
      expect.arrayContaining([
        'installCrx',
        'setExtensionEnabled',
        'isExtensionEnabled',
        'getPermissions',
        'setBrowserDelegate',
        'registerTab',
        'unregisterTab',
        'getActionState',
        'triggerAction'
      ])
    );
    const sessionPasswordsEntry = byName.get('SessionPasswords');
    expect(sessionPasswordsEntry?.instanceMethods?.map((m) => m.name)).toEqual(
      expect.arrayContaining([
        'enable',
        'listSummaries',
        'getSecret',
        'save',
        'remove',
        'importEntries',
        'generatePassword'
      ])
    );
  });

  it('returns visible security state and enforces async navigation safety decisions', async () => {
    const server = http.createServer((req, res) => {
      res.writeHead(200, { 'Content-Type': 'text/html' });
      res.end(`<html><body>${req.url}</body></html>`);
    });
    await new Promise<void>((resolve) => server.listen(0, '127.0.0.1', resolve));
    const address = server.address() as { port: number };
    const baseUrl = `http://127.0.0.1:${address.port}`;

    const ses = session.fromPartition(`persist:cherry-sec-${Date.now()}`);
    try {
      ses.setNavigationSafetyHandler(async (details) => {
        if (details.url.includes('/block')) return { action: 'block', threatType: 'malware' };
        if (details.url.includes('/warn')) return { action: 'warn', threatType: 'phishing' };
        return { action: 'allow' };
      });

      const win = new BrowserWindow({ show: false, webPreferences: { session: ses } });
      await win.loadURL(`${baseUrl}/safe`);
      const safeState = win.webContents.getSecurityState();
      expect(['none', 'warning', 'secure', 'dangerous']).toContain(safeState.level);
      expect(safeState.maliciousContentStatus).toBe('none');

      await win.loadURL(`${baseUrl}/warn`);
      const warnState = win.webContents.getSecurityState();
      expect(warnState.level).toBe('dangerous');
      expect(warnState.maliciousContentStatus).toBe('phishing');

      await expect(win.loadURL(`${baseUrl}/block`)).rejects.toThrow();
    } finally {
      ses.setNavigationSafetyHandler(null);
      await new Promise<void>((resolve) => server.close(() => resolve()));
    }
  });

  it('supports correlated webContents.download(), DownloadPolicyHandler, maxBytes, and session.downloads', async () => {
    const server = http.createServer((req, res) => {
      if (req.url === '/large.bin') {
        res.writeHead(200, { 'Content-Type': 'application/octet-stream' });
        res.end(Buffer.alloc(4096, 0x41));
        return;
      }
      res.writeHead(200, { 'Content-Type': 'text/plain' });
      res.end('hello cherry download');
    });
    await new Promise<void>((resolve) => server.listen(0, '127.0.0.1', resolve));
    const address = server.address() as { port: number };
    const baseUrl = `http://127.0.0.1:${address.port}`;

    const tempDir = fs.mkdtempSync(path.join(os.tmpdir(), 'cherry-dl-spec-'));
    const ses = session.fromPartition(`persist:cherry-dl-${Date.now()}`);
    try {
      ses.setDownloadPolicyHandler(async (details) => {
        if (details.url.includes('/cancel')) {
          return { action: 'cancel', reason: 'blocked-by-policy' };
        }
        if (details.url.includes('/large.bin')) {
          return {
            action: 'allow',
            savePath: path.join(tempDir, 'large.bin'),
            maxBytes: 128
          };
        }
        return {
          action: 'allow',
          savePath: path.join(tempDir, 'ok.txt')
        };
      });

      const win = new BrowserWindow({ show: false, webPreferences: { session: ses } });
      await win.loadURL('about:blank');

      const item = await win.webContents.download({ url: `${baseUrl}/ok.txt` });
      expect(typeof item.getGuid()).toBe('string');
      expect(item.getDangerType()).toBe('not-dangerous');
      expect(typeof item.getInsecureDownloadStatus()).toBe('string');
      expect(item.getOriginalUrl()).toContain('/ok.txt');
      expect(ses.downloads.getByGuid(item.getGuid())).not.toBeNull();
      expect(ses.downloads.getAll().length).toBeGreaterThanOrEqual(1);

      const doneState = await new Promise<string>((resolve) => {
        if (item.getState() !== 'progressing') resolve(item.getState());
        else item.once('done', (_e, state) => resolve(state));
      });
      expect(doneState).toBe('completed');
      expect(item.getHash()).toMatch(/^[a-f0-9]{64}$/);
      expect(fs.readFileSync(path.join(tempDir, 'ok.txt'), 'utf8')).toBe('hello cherry download');

      const largeItem = await win.webContents.download({ url: `${baseUrl}/large.bin` });
      const largeState = await new Promise<string>((resolve) => {
        if (largeItem.getState() !== 'progressing') resolve(largeItem.getState());
        else largeItem.once('done', (_e, state) => resolve(state));
      });
      expect(largeState).toBe('cancelled');

      // Explicit savePath must still consult DownloadPolicyHandler before committing.
      const cancelSavePath = path.join(tempDir, 'explicit-cancel.txt');
      let cancelPolicyCalls = 0;
      ses.setDownloadPolicyHandler(async () => {
        cancelPolicyCalls += 1;
        return { action: 'cancel', reason: 'explicit-savepath-blocked' };
      });
      const explicitCancelledItem = await win.webContents.download({
        url: `${baseUrl}/ok.txt`,
        savePath: cancelSavePath
      });
      const explicitCancelState = await new Promise<string>((resolve) => {
        if (explicitCancelledItem.getState() !== 'progressing') resolve(explicitCancelledItem.getState());
        else explicitCancelledItem.once('done', (_e, state) => resolve(state));
      });
      expect(cancelPolicyCalls).toBe(1);
      expect(explicitCancelState).toBe('cancelled');
      expect(fs.existsSync(cancelSavePath)).toBe(false);

      // Policy allow without overriding savePath must preserve overwrite disposition for item.setSavePath().
      const itemAllowPath = path.join(tempDir, 'item-allow.txt');
      ses.setDownloadPolicyHandler(async () => ({ action: 'allow' }));
      win.webContents.downloadURL(`${baseUrl}/ok.txt`);
      const itemAllowResult = await new Promise<{ state: string; disposition: string }>((resolve) => {
        ses.once('will-download', (_e, item) => {
          item.setSavePath(itemAllowPath);
          item.once('done', (_ev, state) => {
            resolve({ state, disposition: item.getTargetDisposition() });
          });
        });
      });
      expect(itemAllowResult).toEqual({ state: 'completed', disposition: 'overwrite' });
    } finally {
      ses.setDownloadPolicyHandler(null);
      await new Promise<void>((resolve) => server.close(() => resolve()));
      fs.rmSync(tempDir, { recursive: true, force: true });
    }
  });

  it('records, autocompletes, queries, and deletes native session.history only on persistent opt-in sessions', async () => {
    const persistent = session.fromPartition(`persist:cherry-hist-${Date.now()}`);
    persistent.history.enable({ recordWebviews: true });

    await persistent.history.addUrl({
      url: 'https://docs.example.com/guide',
      title: 'Example Guide',
      transition: 'typed'
    });
    await persistent.history.addUrl({
      url: 'https://news.example.com/today',
      title: 'Example News',
      transition: 'link'
    });

    const all = await persistent.history.query({ text: 'example.com' });
    expect(all.length).toBeGreaterThanOrEqual(2);

    const completions = await persistent.history.autocomplete('https://docs.example.com', 5);
    expect(completions[0]?.url).toBe('https://docs.example.com/guide');

    const visits = await persistent.history.getVisits('https://docs.example.com/guide');
    expect(visits.length).toBeGreaterThanOrEqual(1);

    await persistent.history.deleteUrl('https://news.example.com/today');
    const afterDelete = await persistent.history.query({ text: 'news.example.com' });
    expect(afterDelete).toHaveLength(0);

    await persistent.history.deleteAll();
    expect(await persistent.history.query({})).toHaveLength(0);

    // Off-the-record sessions remain no-op and never persist history.
    const incognito = session.fromPartition(`incognito-hist-${Date.now()}`);
    incognito.history.enable();
    await incognito.history.addUrl({ url: 'https://secret.example.com/', title: 'Secret' });
    expect(await incognito.history.query({})).toHaveLength(0);
  });
});
