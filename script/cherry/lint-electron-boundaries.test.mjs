import assert from 'node:assert/strict';
import test from 'node:test';

import { checkFileBoundaries } from './lint-electron-boundaries.mjs';

test('rejects v8/gin includes and types in electron_browser_context.h', () => {
  const violations = checkFileBoundaries(
    'shell/browser/electron_browser_context.h',
    '#include "v8/include/v8-local-handle.h"\nv8::Local<v8::Value> Foo();'
  );
  assert.equal(violations.length, 3);
  assert.equal(violations[0].rule, 'no-v8-in-browser-context-header');
});

test('allows WeakPtr/mojo types and forward-declared gin::Arguments* in electron_browser_context.h', () => {
  const violations = checkFileBoundaries(
    'shell/browser/electron_browser_context.h',
    '#include "base/memory/weak_ptr.h"\nusing DisplayMediaCb = base::OnceCallback<void(gin::Arguments* args)>;'
  );
  assert.deepEqual(violations, []);
});

test('rejects gin/ includes and non-Arguments gin:: types in electron_browser_context.h', () => {
  const violations = checkFileBoundaries(
    'shell/browser/electron_browser_context.h',
    '#include "gin/dictionary.h"\ngin::Dictionary Foo();'
  );
  assert.equal(violations.length, 2);
  assert.equal(violations[0].rule, 'no-v8-in-browser-context-header');
});

test('rejects JavascriptEnvironment::GetIsolate inside destructor', () => {
  const violations = checkFileBoundaries(
    'shell/browser/api/electron_api_extensions.cc',
    'Extensions::~Extensions() {\n  v8::Isolate* isolate = JavascriptEnvironment::GetIsolate();\n}'
  );
  assert.equal(violations.length, 1);
  assert.equal(violations[0].rule, 'no-get-isolate-in-destructor');
});

test('rejects raw_ptr<ElectronBrowserContext> in gin::Wrappable session API headers', () => {
  const violations = checkFileBoundaries(
    'shell/browser/api/electron_api_session_history.h',
    'class SessionHistory : public gin::Wrappable<SessionHistory> {\n  raw_ptr<ElectronBrowserContext> browser_context_;\n};'
  );
  assert.equal(violations.length, 1);
  assert.equal(violations[0].rule, 'no-raw-ptr-context-in-session-api');
});

test('rejects single-shot receiver_.Bind in frame-scoped mojom Driver', () => {
  const violations = checkFileBoundaries(
    'shell/browser/foo_driver.cc',
    '// implements mojom::FooDriver\nvoid FooDriver::Bind(mojo::PendingAssociatedReceiver<mojom::FooDriver> r) {\n  receiver_.Bind(std::move(r));\n}'
  );
  assert.equal(violations.length, 1);
  assert.equal(violations[0].rule, 'no-single-shot-driver-bind');
});

test('rejects custom JSON/crypto persistence in shell/browser/passwords/', () => {
  const violations = checkFileBoundaries(
    'shell/browser/passwords/electron_password_store.cc',
    'const char kFile[] = "CherryPasswords.json";\nbase::ImportantFileWriter::Write();'
  );
  assert.equal(violations.length, 2);
  assert.equal(violations[0].rule, 'no-custom-password-store-persistence');
});

test('rejects SetIsPseudoPartitioned(true) in shell/renderer/', () => {
  const violations = checkFileBoundaries(
    'shell/renderer/renderer_client_base.cc',
    'visited_link_reader_->SetIsPseudoPartitioned(true);'
  );
  assert.equal(violations.length, 1);
  assert.equal(violations[0].rule, 'no-pseudo-partitioned-visited-link');
});

test('rejects SchemeIsCryptographic() bypass on security_state::DANGEROUS', () => {
  const violations = checkFileBoundaries(
    'shell/browser/passwords/electron_password_manager_client.cc',
    'if (GURL(origin).SchemeIsCryptographic() && state.level == security_state::DANGEROUS) return false;'
  );
  assert.equal(violations.length, 1);
  assert.equal(violations[0].rule, 'no-dangerous-http-bypass');
});

test('rejects unbalanced ENABLE_CHERRY_BROWSER_APIS preprocessor guards', () => {
  const violations = checkFileBoundaries(
    'shell/browser/example.cc',
    '#if BUILDFLAG(ENABLE_CHERRY_BROWSER_APIS)\nint x = 1;'
  );
  assert.equal(violations.length, 1);
  assert.equal(violations[0].rule, 'balanced-cherry-buildflag-guards');
});

test('rejects manual UpdateTabSpecificPermissions in extensions host', () => {
  const violations = checkFileBoundaries(
    'shell/browser/extensions/any_helper.cc',
    'void Grant() {\n  ext->permissions_data()->UpdateTabSpecificPermissions(1, perms);\n}'
  );
  assert.equal(violations.length, 1);
  assert.equal(violations[0].rule, 'no-manual-tab-specific-permissions');
});

test('rejects direct unzip calls in shell/browser/extensions/', () => {
  const bad = checkFileBoundaries(
    'shell/browser/extensions/any_unpacker.cc',
    'unzip::Unzip(unzip::LaunchUnzipper(), src, dst, opts, filter_cb, base::DoNothing(), done_cb);'
  );
  assert.equal(bad.length, 1);
  assert.equal(bad[0].rule, 'no-direct-unzip-in-extensions');

  const badInfo = checkFileBoundaries(
    'shell/browser/extensions/any_unpacker.cc',
    'unzip::GetExtractedInfo(unzip::LaunchUnzipper(), src, info_cb);'
  );
  assert.equal(badInfo.length, 1);
  assert.equal(badInfo[0].rule, 'no-direct-unzip-in-extensions');

  const ok = checkFileBoundaries(
    'shell/browser/extensions/any_unpacker.cc',
    'unpacker->StartWithCrx(CRXFileInfo(crx_path, crx_file::VerifierFormat::CRX3));'
  );
  assert.deepEqual(ok, []);
});

test('rejects direct SQLite usage in Chromium-backed services', () => {
  const histViolations = checkFileBoundaries(
    'shell/browser/history/any_history_file.cc',
    'sql::Database db;\nsqlite3_open();'
  );
  assert.equal(histViolations.length, 2);
  assert.equal(histViolations[0].rule, 'no-direct-sqlite-in-chromium-backed-services');

  const pwViolations = checkFileBoundaries('shell/browser/passwords/any_password_file.cc', 'sql::Database db;');
  assert.equal(pwViolations.length, 1);
  assert.equal(pwViolations[0].rule, 'no-direct-sqlite-in-chromium-backed-services');
});
