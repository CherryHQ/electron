# Cherry Browser APIs Architecture (Electron Fork RFC)

This document defines the C++ architecture, GN dependency boundaries, TypeScript API contracts, anti-drift pipeline, and phased verification plan for exposing native Chromium browser capabilities from this Electron fork to Cherry Studio.

## 1. Goals, Non-Goals, and Build Isolation

### Goals

- Expose native Chromium capabilities—site security state and pre-navigation safety throttling, browsing history and `:visited` link tracking, password management and autofill, Chrome MV3 extensions with host delegation, and correlated/policy-gated downloads—as first-class `Session` and `WebContents` APIs.
- Preserve Chromium's battle-tested engine heuristics (`security_state`, `history`, `visitedlink`, `autofill`, `password_manager`, `extensions`) without pulling Chrome's `//chrome/browser/ui` Views/Profile monolith.
- Keep all new capabilities strictly opt-in per `ElectronBrowserContext` / `Session` partition so non-browser partitions (such as Cherry Studio's MiniApp, DevPreview, and HTML Artifact partitions) remain isolated.
- Prevent TypeScript API drift between C++ bindings, `electron.d.ts`, and Cherry Studio consumers.

### Non-Goals

- Rendering Chrome-branded native Views popups, omniboxes, or settings dialogs inside Electron. All UI (security badges, autofill popovers, password save prompts, extension toolbars/popups, download shelves) is rendered by the host application.
- Replacing Cherry Studio's Browser Use tool policies or LLM authorization logic inside Electron C++. Electron provides enforcement primitives (exact-origin checks, `NavigationThrottle::DEFER`, `DetermineDownloadTarget` suspension, `maxBytes` caps); Cherry Studio owns product policies and approval prompts.

### Buildflag and Directory Layout

Gate all fork additions behind a dedicated buildflag in [`buildflags/buildflags.gni`](../../buildflags/buildflags.gni):

```gn
declare_args() {
  enable_cherry_browser_apis = true
}
```

Confine implementation files to dedicated subdirectories so rebases against upstream Electron remain localized:

```text
shell/
├── browser/
│   ├── async_decision_helper.h            # Shared Promise/sync decision bridge
│   ├── security/                          # VisibleSecurityState adapter & NavigationSafetyDelegate
│   ├── history/                           # ElectronHistoryServiceFactory, HistoryTabHelper, VisitedLinkWriter
│   ├── passwords/                         # ElectronPasswordStoreFactory, PasswordManagerClient, AutofillClient
│   ├── extensions/                        # ExtensionBrowserDelegate bridge, tab registry, action state store
│   └── api/                               # SessionDownloads + thin wiring in session, web_contents, download_item
├── renderer/                              # Conditional AutofillAgent / PasswordAutofillAgent / VisitedLinkSlave wiring
└── common/
    ├── browser_api_version.h              # Contract version constant exposed via process.versions
    └── gin_converters/
        └── browser_apis_converter.{h,cc}  # Canonical C++ structs and gin::Converter<T> specializations
```

### Upstream Integration Hot Files (Minimal Hooks Only)

Only minimal delegation hooks belong in existing Electron files:

- [`shell/browser/electron_browser_context.h`](../../shell/browser/electron_browser_context.h) / `.cc`: Lazy per-context attachment of opt-in history, visitedlink, and password store keyed services, plus navigation safety and download policy handlers.
- [`shell/browser/api/electron_api_session.h`](../../shell/browser/api/electron_api_session.h) / `.cc`: Expose `session.history`, `session.passwords`, `session.downloads`, `setNavigationSafetyHandler()`, and `setDownloadPolicyHandler()`.
- [`shell/browser/api/electron_api_web_contents.h`](../../shell/browser/api/electron_api_web_contents.h) / `.cc`: Forward `DidChangeVisibleSecurityState()`, `GetSecurityState()`, `FillSavedCredential()`, and `Download()`.
- [`shell/browser/electron_navigation_throttle.h`](../../shell/browser/electron_navigation_throttle.h) / `.cc`: Support `NavigationThrottle::DEFER` for async `NavigationSafetyDelegate` evaluation.
- [`shell/browser/electron_download_manager_delegate.h`](../../shell/browser/electron_download_manager_delegate.h) / `.cc`: Support async `DetermineDownloadTarget` suspension when a download policy handler is registered.
- [`shell/browser/api/electron_api_download_item.h`](../../shell/browser/api/electron_api_download_item.h) / `.cc`: Expose `GetGuid()`, `GetDangerType()`, `GetInsecureDownloadStatus()`, `GetHash()`, `GetOriginalUrl()`, and `GetTargetDisposition()`.
- [`shell/browser/api/electron_api_extensions.h`](../../shell/browser/api/electron_api_extensions.h) / `.cc`: Expose `installCrx`, `setExtensionEnabled`, `isExtensionEnabled`, `getPermissions`, `setBrowserDelegate`, `registerTab`, `unregisterTab`, `triggerAction`, and `openPopup`.
- [`shell/browser/extensions/electron_extension_tab_util.h`](../../shell/browser/extensions/electron_extension_tab_util.h) / `.cc` and [`shell/browser/extensions/api/extension_action/extension_action_api.cc`](../../shell/browser/extensions/api/extension_action/extension_action_api.cc): Honor partition-scoped tab registration and real per-tab/default action state.

**Patch Minimization Rule**: Prefer Chromium's official `Client`, `Delegate`, and `Observer` extension points over adding entries to `patches/chromium/`. Any unavoidable patch in `patches/chromium/` must include a narrow scope justification and rebase note.

---

## 2. GN Dependency Matrix

Electron's [`BUILD.gn`](../../BUILD.gn) and [`chromium_src/BUILD.gn`](../../chromium_src/BUILD.gn) already link several foundational Chromium targets. Additions are staged by phase:

| Subsystem | Already Linked in Fork Base | New GN Targets Required |
|---|---|---|
| Security State & Throttle | `//components/security_state/content`, `//components/security_state/core` | None (already linked) |
| Controlled Downloads | `//components/download/public/common` | None (already linked) |
| History & Visited Links | `//components/keyed_service/content`, `//components/prefs`, `//components/user_prefs` | `//components/history/core/browser`, `//components/history/content/browser`, `//components/visitedlink/browser`, `//components/visitedlink/renderer` |
| Chrome Extensions | `//extensions/browser`, `//extensions/common`, `//extensions/renderer`, DNR request action & webRequest helpers | Additional Chromium `//extensions/browser/api/*` targets (`declarative_net_request`, `alarms`, `offscreen`, `web_navigation`, `cookies`, `scripting`) as needed |
| Password Manager & Autofill | `//components/os_crypt/async/browser` (plus platform key providers), `//components/sync` | `//components/autofill/core/browser`, `//components/autofill/content/browser`, `//components/autofill/content/renderer`, `//components/password_manager/core/browser`, `//components/password_manager/content/browser`, `//components/password_manager/content/renderer` |

---

## 3. Detailed C++ Design by Subsystem

### 3.1 Site Security State & Navigation Safety (`shell/browser/security/`)

1. **Visible Security State**:
   - In `ElectronApiWebContents`, override `content::WebContentsObserver::DidChangeVisibleSecurityState()`.
   - `SecurityStateSerializer::Build(content::WebContents*)` calls `security_state::GetVisibleSecurityState(web_contents)` and `security_state::GetSecurityLevel(*visible_state, /*used_policy_installed_certificate=*/false)`.
   - Map `net::CertStatus` bitmasks to string enum arrays (`common-name-invalid`, `date-invalid`, `authority-invalid`, `revoked`, `weak-signature`, `weak-key`, `pinned-key-missing`, `unknown`), include `displayed_mixed_content` / `ran_mixed_content`, `malicious_content_status`, and attach `visible_state->certificate` via Electron's existing `X509Certificate` converter.
2. **Async Navigation Safety Throttle**:
   - Extend `ElectronNavigationThrottle` (`WillStartRequest` and `WillRedirectRequest`).
   - When `ElectronBrowserContext` has a `NavigationSafetyHandler` attached, return `NavigationThrottle::DEFER`, invoke the JS handler asynchronously with `{ url, redirectChain, webContentsId, isMainFrame, initiatorOrigin }`, and resume via `Resume()` or `CancelDeferredNavigation(CANCEL_AND_IGNORE)` / custom error page.
   - If the decision returns `action: 'warn'` or `'block'` with `threatType`, record the threat status on a `WebContentsUserData` security override so `GetSecurityState()` reflects `level: 'dangerous'` and the corresponding `maliciousContentStatus`.

### 3.2 Native History & Visited Links (`shell/browser/history/`)

1. **Opt-In Keyed Service**:
   - Register `ElectronHistoryServiceFactory` (`BrowserContextKeyedServiceFactory`) and `VisitedLinkWriter` lazily only when `session.history.enable()` is called for that `ElectronBrowserContext` (never for off-the-record contexts).
   - Store the Chromium History SQLite database inside `browser_context->GetPath()`.
2. **Navigation Recording**:
   - Attach `ElectronHistoryTabHelper` (`WebContentsUserData` + `WebContentsObserver`) when history is enabled for the session (and `recordWebviews` allows `<webview>` guests in that session).
   - Forward `DidFinishNavigation`, `TitleWasSet`, and redirect chains to `history::HistoryService` and `visitedlink::VisitedLinkWriter::AddURL()`, enabling native Frecency scoring, redirect coalescing, and renderer `:visited` styling.
   - Enrich Electron's `did-navigate` event and `NavigationHistory` metadata with `transitionType`, `redirectChain`, and `httpStatusCode`.
3. **JS Surface (`api::SessionHistory`)**:
   - Wrap `HistoryService::QueryHistory`, `QueryURL`, `AddPage`, `DeleteURLs`, `ExpireHistoryBetween`, and `HistoryServiceObserver` (`OnURLVisited`, `OnHistoryDeletions`) as Promise-returning methods and `EventEmitter` events on `session.history`.

### 3.3 Password Manager & Autofill (`shell/browser/passwords/`)

1. **Encrypted Storage**:
   - Register `ElectronPasswordStoreFactory` backed by `password_manager::LoginDatabase` and Electron's already-linked `os_crypt_async::OSCryptAsync` (`Encryptor`), scoped per opt-in `ElectronBrowserContext`.
2. **Thin Browser Clients**:
   - `ElectronPasswordManagerClient` (`password_manager::PasswordManagerClient`) and `ElectronAutofillClient` (`autofill::AutofillClient`) attach to `WebContents` belonging to sessions where `session.passwords.enable()` was called.
   - Override `PromptUserToSaveOrUpdatePassword()` and `ShowAutofillSuggestions()` to emit `password-save-prompt` and `autofill-suggestions` on `api::WebContents` with callback handles (`accept()`, `reject()`, `neverForSite()`, `select(itemId)`, `dismiss()`).
   - Convert suggestion anchor `bounds` from the calling frame's coordinate space to the embedder's root view space (reusing the embedder offset calculation pattern already present in [`shell/browser/electron_autofill_driver.cc`](../../shell/browser/electron_autofill_driver.cc)).
3. **Renderer Agent Wiring (`shell/renderer/`)**:
   - For frames belonging to password-enabled sessions, attach `autofill::AutofillAgent` and `password_manager::PasswordAutofillAgent` (+ `PasswordGenerationAgent`), replacing the `<datalist>`-only [`shell/renderer/electron_autofill_agent.cc`](../../shell/renderer/electron_autofill_agent.cc) path for those frames while preserving `<datalist>` for ordinary frames.
4. **Zero-Plaintext Browser Use Fill (`WebContents::FillSavedCredential`)**:
   - Look up credential by `credentialId` inside `PasswordStoreInterface` on the browser thread.
   - Resolve target `RenderFrameHost` (specified `frameId` or primary main frame).
   - **Hard C++ security gates** before touching the renderer:
     1. Reject if `render_frame_host->GetLastCommittedOrigin()` fails exact-origin match against the credential's `signon_realm` origin (`origin_mismatch`).
     2. Reject if `!network::IsOriginPotentiallyTrustworthy(origin)` or visible security level is `dangerous` (`insecure_context`).
   - Send internal Mojo fill command to `PasswordAutofillAgent` for that frame only (`WebAutofillState::kAutofilled`), optionally triggering form submission without ever exposing the plaintext password to V8, page JS, or IPC return values.

### 3.4 Chrome Extensions with Host Delegation (`shell/browser/extensions/`)

1. **Two-Tier API Split**:
   - **Tier A (Native C++ Chromium MV3)**: Register schemas and `ExtensionFunction` implementations in [`shell/browser/extensions/api/BUILD.gn`](../../shell/browser/extensions/api/BUILD.gn) and [`shell/common/extensions/api/_api_features.json`](../../shell/common/extensions/api/_api_features.json) for `declarativeNetRequest`, `scripting`, `webNavigation`, `cookies`, `alarms`, `offscreen`, `history` (wired to Subsystem 3.2), and `downloads` (wired to Subsystem 3.5).
   - **Tier B (Host-Delegated APIs)**: Retain manifest permission & schema validation in C++ for `tabs`, `windows`, `action`/`browserAction`, `contextMenus`, `sidePanel`, `commands`, and `notifications`; forward state queries and mutations to a registered JS `ExtensionBrowserDelegate`.
2. **Action State & Tab Registry**:
   - Replace logging-only stubs in [`shell/browser/extensions/api/extension_action/extension_action_api.cc`](../../shell/browser/extensions/api/extension_action/extension_action_api.cc) with an `ExtensionActionManager` / per-tab state table that notifies `ExtensionBrowserDelegate.onActionUpdated`.
   - Extend [`shell/browser/extensions/electron_extension_tab_util.h`](../../shell/browser/extensions/electron_extension_tab_util.h) with a per-`BrowserContext` `TabRegistry` populated via `session.extensions.registerTab(webContents, meta)`. Both `<webview>` guests and `WebContentsView` instances registered there become valid extension tabs (receiving content scripts and `chrome.scripting` execution), while unregistered `<webview>` partitions remain strictly invisible to extensions.
3. **Lifecycle & Popup Hosting**:
   - Add CRX unpacking/installation (`installCrx`), enable/disable persistence (`setExtensionEnabled` / `isExtensionEnabled`), permission inspection (`getPermissions`), `triggerAction(extensionId, tabId)`, and `openPopup(extensionId, tabId)` returning an extension-backed `WebContents` that the host renders inside a popover or `WebContentsView`.

### 3.5 Controlled Downloads (`shell/browser/api/electron_api_session_downloads.*` & `shell/browser/electron_download_manager_delegate.cc`)

1. **Async `DetermineDownloadTarget` Hook**:
   - In [`shell/browser/electron_download_manager_delegate.cc`](../../shell/browser/electron_download_manager_delegate.cc), before falling back to `file_dialog::ShowSaveDialog`, check if the owning `ElectronBrowserContext` has a `DownloadPolicyHandler`.
   - Pass `{ guid, url, urlChain, suggestedFilename, mimeType, totalBytes, webContentsId, dangerType, insecureStatus }` to JS.
   - Support three return decisions:
     - `allow`: set `target_path = savePath`, optional `maxBytes` enforcement observer (canceling mid-stream if `GetReceivedBytes() > maxBytes`), and run `callback` without showing an OS save dialog.
     - `prompt`: proceed to existing `ShowSaveDialog` flow with optional `defaultPath`.
     - `cancel`: cancel the `DownloadItem` immediately and resolve `DetermineDownloadTarget` with an empty target so nothing is committed to the user's disk.
2. **Correlated `webContents.download(options)`**:
   - Use `DownloadUrlParameters::set_callback(base::BindOnce(...))` on `DownloadManager::DownloadUrl` to resolve a `Promise<DownloadItem>` with the exact `download::DownloadItem*` created for that request (avoiding URL-matching races in `will-download`).
   - Support `headers`, `savePath`, `prompt: false`, and `maxBytes`.
3. **Extended `DownloadItem` & `session.downloads`**:
   - Expose `getGuid()`, `getDangerType()`, `getInsecureDownloadStatus()`, `getHash()` (from `download::DownloadItem::GetHash()`), `getOriginalUrl()`, and `getTargetDisposition()` on `api::DownloadItem`.
   - Expose `session.downloads.getAll()` and `session.downloads.getByGuid(guid)` backed by `content::DownloadManager::GetAllDownloads()`.

---

## 4. TypeScript API Contract Reference

The types below define the authoritative contract to be authored in `docs/api/` and `docs/api/structures/`:

```ts
export type SecurityLevel = 'none' | 'secure' | 'warning' | 'dangerous'

export type CertStatusFlag =
  | 'common-name-invalid'
  | 'date-invalid'
  | 'authority-invalid'
  | 'revoked'
  | 'weak-signature'
  | 'weak-key'
  | 'pinned-key-missing'
  | 'unknown'

export type MaliciousContentStatus = 'none' | 'malware' | 'phishing' | 'unwanted' | 'billing'

export interface SecurityState {
  level: SecurityLevel
  schemeIsCryptographic: boolean
  certStatus: CertStatusFlag[]
  displayedMixedContent: boolean
  ranMixedContent: boolean
  maliciousContentStatus: MaliciousContentStatus
  certificate?: Electron.Certificate
}

export interface NavigationSafetyDetails {
  url: string
  redirectChain: string[]
  webContentsId: number
  isMainFrame: boolean
  initiatorOrigin?: string
}

export interface NavigationSafetyDecision {
  action: 'allow' | 'block' | 'warn'
  threatType?: Exclude<MaliciousContentStatus, 'none'>
}

export interface HistoryItem {
  id: string
  url: string
  title: string
  lastVisitTime: number
  visitCount: number
  typedCount: number
}

export interface HistoryVisit {
  visitId: string
  visitTime: number
  transition: string
  referringVisitId?: string
}

export interface SessionHistory {
  enable(options?: { maxDays?: number; recordWebviews?: boolean }): void
  query(options: { text?: string; startTime?: number; endTime?: number; maxResults?: number }): Promise<HistoryItem[]>
  autocomplete(prefix: string, maxResults?: number): Promise<HistoryItem[]>
  getVisits(url: string): Promise<HistoryVisit[]>
  addUrl(entry: {
    url: string
    title?: string
    visitTime?: number
    transition?: 'link' | 'typed' | 'imported'
  }): Promise<void>
  deleteUrl(url: string): Promise<void>
  deleteRange(startTime: number, endTime: number): Promise<void>
  deleteAll(): Promise<void>
  on(event: 'visited', listener: (item: HistoryItem) => void): this
  on(event: 'visit-removed', listener: (info: { allHistory: boolean; urls: string[] }) => void): this
}

export interface CredentialSummary {
  id: string
  origin: string
  username: string
  displayName?: string
  createdAt: number
  lastUsedAt?: number
  blockedByUser: boolean
}

export interface CredentialSecret extends CredentialSummary {
  password: string
}

export interface SessionPasswords {
  enable(): void
  listSummaries(filter?: { origin?: string }): Promise<CredentialSummary[]>
  getSecret(id: string): Promise<CredentialSecret | null>
  save(entry: { origin: string; username: string; password: string }): Promise<CredentialSummary>
  remove(id: string): Promise<void>
  importEntries(entries: Array<{ origin: string; username: string; password: string }>): Promise<{
    imported: number
    skipped: number
  }>
  generatePassword(length?: number): string
}

export interface PasswordSavePrompt {
  promptId: string
  origin: string
  username: string
  isUpdate: boolean
  accept(): void
  reject(): void
  neverForSite(): void
}

export interface AutofillSuggestionRequest {
  requestId: string
  frameId: number
  origin: string
  bounds: Electron.Rectangle
  kind: 'password' | 'username' | 'otp' | 'datalist'
  items: Array<{ id: string; label: string; sublabel?: string; credentialId?: string }>
  select(itemId: string): void
  dismiss(): void
}

export interface FillCredentialResult {
  filled: boolean
  reason?: 'origin_mismatch' | 'insecure_context' | 'no_login_form' | 'not_found'
}

export interface ExtensionActionState {
  title: string
  badgeText: string
  badgeBgColor: string
  enabled: boolean
  popupUrl?: string
  iconDataUrl?: string
}

export interface ExtensionTabMeta {
  windowId: number
  index: number
  active: boolean
}

export interface ExtensionBrowserDelegate {
  listWindows(): Array<{ windowId: number; focused: boolean; tabIds: number[]; activeTabId?: number }>
  createTab(options: { url?: string; windowId?: number; active?: boolean; openerTabId?: number }): Promise<number>
  closeTab(tabId: number): Promise<void>
  activateTab(tabId: number): Promise<void>
  updateTab(tabId: number, patch: { url?: string; active?: boolean; muted?: boolean }): Promise<void>
  onActionUpdated(extensionId: string, tabId: number | null, state: ExtensionActionState): void
  onContextMenusChanged(extensionId: string, items: Array<Record<string, unknown>>): void
  onSidePanelChanged(extensionId: string, tabId: number | null, state: { enabled: boolean; path?: string }): void
}

export interface DownloadPolicyDetails {
  guid: string
  url: string
  urlChain: string[]
  suggestedFilename: string
  mimeType: string
  totalBytes: number
  webContentsId?: number
  dangerType: string
  insecureStatus: string
}

export type DownloadPolicyDecision =
  | { action: 'allow'; savePath: string; maxBytes?: number }
  | { action: 'prompt'; defaultPath?: string }
  | { action: 'cancel'; reason?: string }

export interface WebContentsDownloadOptions {
  url: string
  headers?: Record<string, string>
  savePath?: string
  prompt?: boolean
  maxBytes?: number
}

export interface SessionDownloads {
  getAll(): Electron.DownloadItem[]
  getByGuid(guid: string): Electron.DownloadItem | null
}
```

---

## 5. TypeScript Anti-Drift Pipeline in Electron

Electron generates `electron.d.ts` from Markdown API documentation (`docs/api/*.md` and `docs/api/structures/*.md`) via `npm run create-typescript-definitions` (see [`package.json`](../../package.json)), not directly from C++ headers. To guarantee C++, `.d.ts`, and Cherry Studio never diverge:

1. **Authoritative Docs Generation**: Every new method, event, property, and structure must be documented in `docs/api/` and `docs/api/structures/`, validated by `npm run lint:docs` and `npm run create-typescript-definitions`, and packaged via [`script/release/release-assets.json`](../../script/release/release-assets.json) (`electron.d.ts`).
2. **Typed C++ Serialization**: All V8 dictionary conversions for these APIs must live in `shell/common/gin_converters/browser_apis_converter.{h,cc}` using named C++ structs and `gin::Converter<T>`—never ad-hoc string keys scattered across `.cc` handlers.
3. **Runtime Contract Tests (`spec/cherry-browser-apis-contract-spec.ts`)**:
   - Load `electron-api.json` generated in the same build/test invocation (`script/spec-runner.js`).
   - Assert via runtime reflection that every documented class property/method (`session.history`, `session.passwords`, `session.downloads`, `session.extensions.*`, `webContents.getSecurityState`, `webContents.download`, `webContents.fillSavedCredential`, `DownloadItem` security getters) exists on live Electron instances.
   - Validate live return objects and emitted event payloads against runtime schemas matching `electron.d.ts`.
4. **Contract Version & Breaking-Change Gate**:
   - Expose `process.versions['cherry-browser-api']` (SemVer string, e.g., `'1.0.0'`).
   - Add a CI diff script comparing the PR's `electron-api.json` against the base branch; removing/renaming symbols, adding required parameters, or widening nullable return types requires a major contract version bump.
5. **Cross-Repo Fast Typecheck**:
   - Electron CI PRs touching `docs/api/` or `shell/browser/` browser APIs run `npm run create-typescript-definitions` (seconds, no C++ compile needed) and run Cherry Studio's TypeScript check against the newly generated `electron.d.ts`.

---

## 6. Phased Implementation and Verification Matrix

| Phase | Scope | C++ / GN Deliverables | `spec/` Verification Tests |
|---|---|---|---|
| **Phase 1** | Security State, Controlled Downloads & Anti-Drift | `shell/browser/security/`, `electron_api_session_downloads.*`, `ElectronNavigationThrottle` `DEFER`, `DetermineDownloadTarget` policy hook, `webContents.download()`, `DownloadItem` getters, `cherry-browser-api` version | `spec/cherry-browser-apis-contract.spec.ts` (TLS errors, mixed content, async navigation block/warn, correlated `download()`, `maxBytes` abort, policy cancel/allow without dialog, `electron-api.json` reflection) |
| **Phase 2** | Native History & Visited Links | Link `//components/history/*` & `//components/visitedlink/*`, `ElectronHistoryServiceFactory`, `ElectronHistoryTabHelper`, `api::SessionHistory`, navigation metadata | `spec/cherry-history-spec.ts` (redirect coalescing, Frecency `autocomplete`, `:visited` persistence, partition isolation) |
| **Phase 3** | Native MV3 Extensions | Enable Tier A C++ MV3 APIs, `ExtensionBrowserDelegate`, `ElectronExtensionTabUtil` tab registry, `extension_action_api.cc` state store, CRX install & enable/disable | `spec/cherry-extensions-spec.ts` (DNR, `scripting`, `action` badge/popup, `<webview>`/`WebContentsView` tab isolation, benchmark extension fixtures) |
| **Phase 4** | Password Manager & Autofill | Link `//components/autofill/*` & `//components/password_manager/*`, `ElectronPasswordStoreFactory`, thin clients, renderer agent wiring, `fillSavedCredential()` | `spec/cherry-passwords-spec.ts` (`os_crypt` persistence, SPA/two-step/iframe prompts, embedder coordinate transform, C++ origin & secure-context rejection on `fillSavedCredential`) |
