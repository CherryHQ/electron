# Electron & Chromium C++ Reference Patterns

Copy-ready patterns aligned with Electron 45 (CppGC `gin::Wrappable`, Chromium 148+ base/content/mojo idioms).

## 1. GC-Managed `gin::Wrappable<T>` API Object

```cpp
// Header (shell/browser/api/electron_api_example.h)
#ifndef ELECTRON_SHELL_BROWSER_API_ELECTRON_API_EXAMPLE_H_
#define ELECTRON_SHELL_BROWSER_API_ELECTRON_API_EXAMPLE_H_

#include <string>

#include "base/memory/weak_ptr.h"
#include "gin/wrappable.h"
#include "shell/common/gin_helper/promise.h"
#include "v8/include/v8-forward.h"

namespace electron {
class ElectronBrowserContext;
}

namespace electron::api {

class ExampleApi final : public gin::Wrappable<ExampleApi> {
 public:
  static ExampleApi* Create(v8::Isolate* isolate,
                            ElectronBrowserContext* browser_context);

  explicit ExampleApi(ElectronBrowserContext* browser_context);
  ~ExampleApi() override;

  ExampleApi(const ExampleApi&) = delete;
  ExampleApi& operator=(const ExampleApi&) = delete;

  // gin::Wrappable:
  static gin::WrapperInfo kWrapperInfo;
  static const char* GetClassName() { return "ExampleApi"; }
  gin::ObjectTemplateBuilder GetObjectTemplateBuilder(
      v8::Isolate* isolate) override;
  const gin::WrapperInfo* wrapper_info() const override;
  const char* GetHumanReadableName() const override;

 private:
  v8::Local<v8::Promise> DoWork(v8::Isolate* isolate, const std::string& input);

  // GC-managed wrappers can outlive BrowserContext shutdown; always hold WeakPtr.
  base::WeakPtr<ElectronBrowserContext> browser_context_;
};

}  // namespace electron::api

#endif  // ELECTRON_SHELL_BROWSER_API_ELECTRON_API_EXAMPLE_H_
```

Register an enum tag in `shell/common/gin_helper/wrappable_pointer_tags.h` and allocate with `cppgc::MakeGarbageCollected<ExampleApi>(isolate->GetCppHeap()->GetAllocationHandle(), browser_context)` using `MakeWrapperInfo(kElectronExampleApi)`.

## 2. `KeyedService` + `WebContentsObserver` + Isolate Dispose Guard

```cpp
class ExampleClient final
    : public content::WebContentsObserver,
      public content::WebContentsUserData<ExampleClient>,
      private gin::PerIsolateData::DisposeObserver {
 public:
  ~ExampleClient() override {
    if (observed_isolate_) {
      gin::PerIsolateData::From(observed_isolate_)->RemoveDisposeObserver(this);
    }
  }

  void ObserveIsolate(v8::Isolate* isolate) {
    if (observed_isolate_ == isolate || isolate_disposed_)
      return;
    if (observed_isolate_) {
      gin::PerIsolateData::From(observed_isolate_)->RemoveDisposeObserver(this);
    }
    observed_isolate_ = isolate;
    if (observed_isolate_) {
      gin::PerIsolateData::From(observed_isolate_)->AddDisposeObserver(this);
    }
  }

 private:
  void OnBeforeDispose(v8::Isolate* isolate) override {
    isolate_disposed_ = true;
    observed_isolate_ = nullptr;
  }
  void OnBeforeMicrotasksRunnerDispose(v8::Isolate*) override {}
  void OnDisposed() override {}

  raw_ptr<v8::Isolate> observed_isolate_ = nullptr;
  bool isolate_disposed_ = false;
  base::WeakPtrFactory<ExampleClient> weak_factory_{this};  // Always last.
};
```

## 3. Sequence-Checked Async State-Machine Operation

```cpp
class AsyncTaskOperation final
    : public base::RefCountedThreadSafe<AsyncTaskOperation> {
 public:
  using Callback = base::OnceCallback<void(base::expected<Result, std::string>)>;

  AsyncTaskOperation(scoped_refptr<base::SequencedTaskRunner> task_runner,
                     Callback callback)
      : task_runner_(std::move(task_runner)), callback_(std::move(callback)) {}

  void Start();

 private:
  friend class base::RefCountedThreadSafe<AsyncTaskOperation>;
  ~AsyncTaskOperation() = default;

  void OnStepOneDone(bool ok);
  void OnStepTwoDone(base::expected<Result, std::string> result);

  void Finish(base::expected<Result, std::string> result) {
    DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
    // Always sever reverse handles / cancel closures on every exit path.
    cancel_handle_.Reset();
    if (result.has_value()) {
      cleanup_on_failure_.ReplaceClosure(base::DoNothing());
    }
    if (callback_) {
      std::move(callback_).Run(std::move(result));
    }
  }

  SEQUENCE_CHECKER(sequence_checker_);
  scoped_refptr<base::SequencedTaskRunner> task_runner_;
  base::OnceClosure cancel_handle_;
  base::ScopedClosureRunner cleanup_on_failure_;
  Callback callback_;
};
```

## 4. Frame-Scoped Associated Mojo Interface

```cpp
// Renderer side (instantiated in RenderFrameCreated)
class ExampleFrameHelper final : public content::RenderFrameObserver,
                                 public mojom::ExampleFrameInterface {
 public:
  explicit ExampleFrameHelper(content::RenderFrame* render_frame)
      : content::RenderFrameObserver(render_frame) {
    render_frame->GetAssociatedInterfaceRegistry()
        ->AddInterface<mojom::ExampleFrameInterface>(base::BindRepeating(
            &ExampleFrameHelper::BindReceiver, base::Unretained(this)));
  }

  ExampleFrameHelper(const ExampleFrameHelper&) = delete;
  ExampleFrameHelper& operator=(const ExampleFrameHelper&) = delete;

 private:
  ~ExampleFrameHelper() override = default;

  void BindReceiver(
      mojo::PendingAssociatedReceiver<mojom::ExampleFrameInterface> receiver) {
    receivers_.Add(this, std::move(receiver));
  }

  void OnDestruct() override { delete this; }

  void PerformAction(PerformActionCallback callback) override {
    std::move(callback).Run();
  }

  mojo::AssociatedReceiverSet<mojom::ExampleFrameInterface> receivers_;
};
```

On the browser side, capture `content::WeakDocumentPtr` + `content::FrameTreeNodeId` before async gaps, re-verify frame/origin identity on resume, and wrap Mojo reply callbacks with `mojo::WrapCallbackWithDefaultInvokeIfNotRun(...)` so disconnected frames settle caller promises cleanly.
