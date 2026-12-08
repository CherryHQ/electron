---
name: chromium-cpp-standards
description: Chromium and Electron C++ coding standards and architectural conventions for shell/ and chromium_src/. Use when writing, reviewing, or refactoring C++ (.cc, .h) or Objective-C++ (.mm) code in this Electron repository to enforce Chromium ownership, sequence threading, state-machine design, explicit error propagation, RAII cleanup, Electron gin_helper/API conventions, and repo linters.
---

# Chromium & Electron C++ Coding Standards

Repository-wide C++ and Objective-C++ engineering standards for `shell/` and `chromium_src/`, grounded in Electron's multi-process architecture, Chromium C++ conventions, `.clang-format`, `.clang-tidy`, `script/lint.js`, and `BUILD.gn`.

Generic ISO C++ guides that assume exceptions, `std::shared_ptr`, `std::mutex`-heavy design, `.cpp` extensions, or `snake_case` classes conflict with Chromium's compiler profile and must **not** be followed here.

## 1. Multi-Process Architecture & Layer Boundaries

- **Process isolation by directory**:
  - `shell/app/`: process startup and `ContentMainDelegate` setup.
  - `shell/browser/`: main-process subsystems, UI (`ui/`), platform code (`mac/`, `win/`, `linux/`), networking (`net/`), and JS-exposed bindings (`api/`).
  - `shell/renderer/`: Blink/V8 renderer integration (`api/`, `context_bridge/`).
  - `shell/common/`: cross-process utilities, Mojo schemas (`api/*.mojom`), `gin_helper/`, and `gin_converters/`.
  - `shell/utility/` & `shell/services/`: sandboxed utility hosts and out-of-process services.
  - `chromium_src/` & `patches/`: upstream integration and minimal patch series.
- **Strict dependency direction**:
  - `shell/common/` must never depend on `shell/browser/` or `shell/renderer/`.
  - Core browser objects (such as `ElectronBrowserContext` headers) must stay free of `v8/` and non-forward `gin/` dependencies so core state remains decoupled from JS wrappers.
  - Isolate platform-specific UI/OS code in `_mac.mm`, `_win.cc`, `_linux.cc`, or `_views.cc` gated by `BUILDFLAG(...)` / `TOOLKIT_VIEWS`.
- **Upstream-first design**: Reuse Chromium services, observers, and security boundaries (`//content`, `//components`, `//extensions`, `//net`) instead of writing parallel state machines or accessing Chromium internal storage directly. Only add entries under `patches/` when Electron's layer genuinely cannot express the behavior. When `//chrome/browser/` cannot be linked directly (because it pulls `Profile`/`Browser`/Sync/UI) and Electron implements a thin orchestrator over `//content` and `//components`, treat the corresponding `//chrome/browser/` implementation as the behavioral spec and audit four recurring divergence classes:
  - **Multi-state and cross-restart lifecycles**: Handle non-terminal interruptions/resumes and re-check persisted state across session restarts so in-memory caches stay accurate and observers remain attached.
  - **In-memory vs. persisted truth and disk cleanup**: Synchronize persisted preferences/metadata and delete superseded version directories or artifacts on every replacement, upgrade, and rejection path.
  - **Async backend failure and drop semantics**: Never assume void callbacks, boolean stubs, or queued DB tasks imply write success or execution; verify persistence when needed and settle pending promises if backend queues drain on shutdown/open failure.
  - **Read vs. write policy separation**: Keep save/prompt suppression flags separate from autofill/read eligibility unless the contract explicitly unifies them.

## 2. Chromium C++ Language Profile & Hard Prohibitions

Electron compiles with `-fno-exceptions`, `-fno-rtti`, `-Werror`, `-Wshadow`, `-Wexit-time-destructors`, `-Wthread-safety`, `-Wunsafe-buffer-usage`, and Clang plugins (`find-bad-constructs`, `raw-ptr-plugin`, `blink-gc-plugin`, `unsafe-buffers`).

| Prohibited | Required Replacement | Why |
|---|---|---|
| `throw` / `try` / `catch` | `base::expected<T, E>`, `std::optional<T>`, `bool` | Built with `-fno-exceptions` |
| `std::shared_ptr` / `std::make_shared` | `std::unique_ptr`, `scoped_refptr<T>`, `base::WeakPtr<T>` | Explicit single vs refcounted ownership |
| Raw `T*` fields & container elements | `raw_ptr<T>`, `raw_ref<T>` | Enforced by `raw-ptr-plugin` |
| Raw pointer + length / C arrays | `base::span<T>`, `std::array`, `std::vector` | Enforced by `-Wunsafe-buffer-usage` |
| Non-trivial static / global variables | `base::NoDestructor<T>` | Enforced by `-Wexit-time-destructors` |
| Raw `new` / `delete`, `malloc` / `free` | `std::make_unique`, `base::MakeRefCounted`, `cppgc::MakeGarbageCollected` | RAII and heap safety |
| `<iostream>` / `std::endl` / C casts | `LOG(...)` / `DLOG(...)` / `VLOG(...)`, `static_cast` | Chromium logging and cast safety |

## 3. Ownership, Lifetimes & Observer Discipline

- **Single ownership first**: Default to `std::unique_ptr<T>`. Use `base::RefCounted` / `base::RefCountedThreadSafe` (with `BrowserThread::DeleteOn*` traits where needed) only when multiple owners genuinely share lifetime across objects or sequences.
- **Weak callbacks**: Declare `base::WeakPtrFactory<T> weak_factory_{this};` as the **last** member field so weak pointers invalidate before other fields tear down.
- **Observer & RAII cleanup**:
  - Manage subscriptions and observers with `base::ScopedObservation`, `base::CallbackListSubscription`, `base::ScopedClosureRunner`, and `base::AutoReset`.
  - Use Chromium lifecycle hooks rather than ad-hoc registries: `BrowserContextKeyedServiceFactory` (`KeyedService::Shutdown()`), `content::WebContentsUserData<T>`, `content::WebContentsObserver` (`RenderFrameDeleted`, `WebContentsDestroyed`), and `content::RenderFrameObserver` (`OnDestruct()`).
  - Clean up per-frame caches on `RenderFrameDeleted` so stale frame state never accumulates.
- **Zero reference cycles**: When an async operation, utility client, or `mojo::Remote` holds callbacks back into owner state, unconditionally reset cancel closures and reverse handles on **every** exit path (success, error, cancel, and teardown).

## 4. Concurrency, Sequences & Async State Machines

- **Sequences over locks**: Model concurrency via `content::BrowserThread::UI` / `IO`, `base::SequencedTaskRunner`, `base::ThreadPool`, and `base::SequenceBound<T>` rather than `std::mutex` or `std::condition_variable`.
- **Sequence verification**: Guard single-sequence stateful classes with `SEQUENCE_CHECKER(sequence_checker_);` and assert `DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);` on entry points and destructors.
- **Locks when unavoidable**: Use `base::Lock` + `base::AutoLock` with `GUARDED_BY(lock_)` annotations, and **never** invoke callbacks while holding a lock.
- **Capture discipline**: Never capture local stack variables by reference (`[&]`) in `base::BindOnce` or cross-sequence tasks.
- **State-machine objects over nested lambdas**: Any multi-stage async workflow with more than two sequential hops **must** use a dedicated operation/state-machine class (owning its transient state, cancel handles, and RAII cleanup via `base::ScopedClosureRunner`) rather than deeply nested lambdas passing mutable heap bags.

## 5. Mojo IPC & Process Security Boundaries

- **Untrusted renderer/JS boundary**: Validate every IPC argument and JS option at the `shell/browser/` boundary (types, numeric bounds, finite numbers, active lifecycle state, origin, and security checks) and return structured errors or reject promises cleanly instead of hitting `CHECK` crashes on malformed input.
- **Frame-scoped associated interfaces**: Bind frame-scoped associated receivers with `mojo::AssociatedReceiverSet<T>` (or explicitly `reset()` before `Bind()`) so document navigations and re-binds never trigger `CHECK` failures on single-shot receivers.
- **Async frame validation**: Capture `content::WeakDocumentPtr` alongside `content::FrameTreeNodeId`; when async work resumes, re-verify the `RenderFrameHost*` is valid, matches the `FrameTreeNodeId`, and still satisfies origin/security preconditions.
- **Guaranteed reply settlement**: Wrap Mojo reply callbacks that gate JS promises with `mojo::WrapCallbackWithDefaultInvokeIfNotRun` so renderer exits or disconnects settle callers cleanly.

## 6. V8, Gin, CppGC & Electron API Conventions

- **Modern CppGC wrappers**: Prefer `gin::Wrappable<T>` allocated via `cppgc::MakeGarbageCollected<T>` over legacy `gin::DeprecatedWrappable`, with an enum entry in `shell/common/gin_helper/wrappable_pointer_tags.h`, `MakeWrapperInfo(...)`, `Trace(cppgc::Visitor*) const override` for `cppgc::Member<T>` fields, and `gin_helper::SelfKeepAlive<T>` only while native async work requires keeping the wrapper alive.
- **Gin helpers & JS boundaries**:
  - Build templates via `gin_helper::ObjectTemplateBuilder` (using `.SetMethod(...)`, `.SetProperty(...)`), parse options with `gin_helper::Dictionary`, emit events via `gin_helper::EventEmitterMixin<T>`, and wrap async methods with move-only `gin_helper::Promise<T>`.
  - Wrap isolate access in explicit `v8::HandleScope` and `v8::Context::Scope` before constructing V8 values in async callbacks.
- **Isolate teardown safety**: Never call `JavascriptEnvironment::GetIsolate()` inside a C++ destructor (the isolate may already be tearing down). Observe destruction via `gin::PerIsolateData::DisposeObserver` or `gin_helper::CleanedUpAtExit`.
- **Context lifetimes in GC wrappers**: Hold `base::WeakPtr<ElectronBrowserContext>` rather than raw `ElectronBrowserContext*` in GC-managed wrapper objects whose JS references can outlive `BrowserContext` shutdown.
- **Behavioral & contract rigor**:
  - Never swallow backend errors into empty containers or false success results.
  - Never leave unimplemented placeholder parameters (`(void)option;`) in shipping API handlers—either implement the documented contract or omit it from `docs/api/`.
  - Extract a single shared predicate when multiple code paths enforce the same domain rule, and keep option flags orthogonal rather than doing exact equality checks on combined bitmasks.
  - Verify full subsystem state-transition matrices (fresh create, active update, inactive/disabled update, invalid transition/downgrade rejection, option combinations, rollback).

## 7. Naming, Formatting, Build & Documentation Sync

- **Files & headers**: `.cc` / `.h` (and `.mm` for Objective-C++), `snake_case` filenames, self-contained headers with `ELECTRON_<PATH>_H_` include guards, and Chromium include order (matching header, C system headers, C++ stdlib headers, Chromium/Electron headers).
- **Symbols & types**: `PascalCase` classes/structs/methods, `kPascalCase` constants and `enum class` enumerators, `snake_case_` member fields, `snake_case()` for cheap inline accessors only, `const`/`constexpr` by default, `explicit` single-arg constructors, `override` on all overridden virtuals.
- **Clang-Tidy & performance hygiene**: Pass cheap scalars by value and non-trivial objects by `const&` or sink-value (`std::move`), avoid range-for copies (`const auto&`), and eliminate unnecessary temporaries (`performance-for-range-copy`, `performance-use-std-move`, `performance-unnecessary-copy-initialization`).
- **Build & API sync**: Register new sources alphabetically in `filenames.gni`, configure targets/flags in `BUILD.gn` and `buildflags/buildflags.gni`, keep internal linked bindings typed in `typings/`, and keep public APIs synchronized with `docs/api/*.md` (including YAML API history blocks).

## 8. Reference Patterns & Verification

See [Electron C++ Patterns](./references/electron-cpp-patterns.md) for copy-ready C++23 templates covering GC-managed `gin::Wrappable<T>`, `KeyedService` + `PerIsolateData::DisposeObserver`, async state-machine operations, and frame-scoped Mojo interfaces.

```bash
# Format C++ / Objective-C++ changes
npm run lint:clang-format

# Run Chromium clang-format + cpplint checks
node script/lint.js --cpp --objc

# Run Cherry boundary checks and unit tests
npm run lint:cherry-boundaries
node --test script/cherry/lint-electron-boundaries.test.mjs

# Incremental dev build
./script/cherry/dev-build.sh --dev --jobs 32
```

Before finishing any C++ change:

- [ ] No exceptions, `std::shared_ptr`, raw `new`/`delete`, C casts, or unsafe pointer/length buffers.
- [ ] All non-owning heap fields use `raw_ptr<T>` (or `WeakPtr<ElectronBrowserContext>` in GC wrappers) and clear observer/frame caches on deletion.
- [ ] Multi-step async flows use a `SEQUENCE_CHECKER`-guarded operation/state machine with RAII cleanup and zero reference cycles.
- [ ] Browser boundary validates untrusted renderer/JS arguments cleanly, uses `WeakDocumentPtr` + `FrameTreeNodeId` across async hops, and avoids calling `GetIsolate()` in destructors.
- [ ] Backend failures propagate cleanly, all documented options are implemented, and state-transition edge cases (create, update enabled/disabled, invalid transition, rollback) are verified.
- [ ] Thin Electron orchestrators over `//components` match `//chrome/browser/` semantics across restart, interruption/resume, backend failure/drop, disk cleanup, and read/write policy boundaries.
- [ ] New files are added to `filenames.gni`, public docs match implementation, and `lint.js --cpp` / `lint:cherry-boundaries` pass.
