// Copyright (c) 2026 Cherry Studio.
// Use of this source code is governed by the MIT license that can be
// found in the LICENSE file.

#ifndef ELECTRON_SHELL_BROWSER_ASYNC_DECISION_HELPER_H_
#define ELECTRON_SHELL_BROWSER_ASYNC_DECISION_HELPER_H_

#include <memory>
#include <optional>
#include <utility>

#include "base/functional/bind.h"
#include "base/functional/callback.h"
#include "base/memory/ref_counted.h"
#include "base/time/time.h"
#include "base/timer/timer.h"
#include "content/public/browser/browser_task_traits.h"
#include "content/public/browser/browser_thread.h"
#include "gin/converter.h"
#include "shell/browser/javascript_environment.h"
#include "shell/common/gin_converters/callback_converter.h"
#include "shell/common/gin_helper/node_entry_scope.h"
#include "v8/include/v8-context.h"
#include "v8/include/v8-exception.h"
#include "v8/include/v8-function.h"
#include "v8/include/v8-isolate.h"
#include "v8/include/v8-local-handle.h"
#include "v8/include/v8-locker.h"
#include "v8/include/v8-microtask-queue.h"
#include "v8/include/v8-promise.h"

namespace electron::browser_apis {

template <typename Decision>
class AsyncDecisionGuard
    : public base::RefCounted<AsyncDecisionGuard<Decision>> {
 public:
  explicit AsyncDecisionGuard(
      base::OnceCallback<void(std::optional<Decision>)> callback,
      base::TimeDelta timeout = base::Seconds(30))
      : callback_(std::move(callback)) {
    if (timeout.is_positive()) {
      timeout_timer_.Start(
          FROM_HERE, timeout,
          base::BindOnce(&AsyncDecisionGuard::Finish, base::Unretained(this),
                         std::nullopt));
    }
  }

  void Finish(std::optional<Decision> decision) {
    timeout_timer_.Stop();
    if (!callback_)
      return;
    auto cb = std::move(callback_);
    std::move(cb).Run(std::move(decision));
  }

 private:
  friend class base::RefCounted<AsyncDecisionGuard<Decision>>;
  ~AsyncDecisionGuard() {
    timeout_timer_.Stop();
    // Never run callbacks synchronously here: dtor may run in a V8 GC
    // weak callback where re-entering C++/V8 causes a fatal crash.
    if (callback_ && content::BrowserThread::IsThreadInitialized(
                         content::BrowserThread::UI)) {
      content::GetUIThreadTaskRunner({})->PostTask(
          FROM_HERE, base::BindOnce(std::move(callback_), std::nullopt));
    }
  }

  base::OnceCallback<void(std::optional<Decision>)> callback_;
  base::OneShotTimer timeout_timer_;
};

// Invokes a JS decision callback that returns either Decision directly or a
// Promise<Decision>, guaranteeing |on_complete| is called once on the UI
// thread (with std::nullopt on rejection, exception, timeout, or teardown).
template <typename Details, typename Decision>
void InvokeAsyncDecisionHandler(
    const base::RepeatingCallback<v8::Local<v8::Value>(const Details&)>&
        handler,
    const Details& details,
    base::OnceCallback<void(std::optional<Decision>)> on_complete) {
  DCHECK_CURRENTLY_ON(content::BrowserThread::UI);
  if (!handler) {
    std::move(on_complete).Run(std::nullopt);
    return;
  }
  v8::Isolate* isolate = JavascriptEnvironment::GetIsolate();

  auto guard = base::MakeRefCounted<AsyncDecisionGuard<Decision>>(
      std::move(on_complete));

  v8::Locker locker(isolate);
  v8::HandleScope handle_scope(isolate);
  v8::Local<v8::Context> current_context = isolate->GetCurrentContext();
  std::optional<v8::Context::Scope> outer_context_scope;
  std::optional<gin_helper::NodeEntryScope> node_scope;
  if (!current_context.IsEmpty()) {
    outer_context_scope.emplace(current_context);
    node_scope.emplace(current_context, current_context->Global());
  }
  v8::TryCatch try_catch(isolate);
  v8::Local<v8::Value> result = handler.Run(details);
  if (try_catch.HasCaught() || result.IsEmpty()) {
    guard->Finish(std::nullopt);
    return;
  }

  if (result->IsPromise()) {
    v8::Local<v8::Promise> promise = result.As<v8::Promise>();
    v8::Local<v8::Context> context =
        promise->GetCreationContext(isolate).FromMaybe(
            isolate->GetCurrentContext());
    if (context.IsEmpty()) {
      guard->Finish(std::nullopt);
      return;
    }
    v8::Context::Scope context_scope(context);

    auto resolve_cb = base::BindOnce(
        [](scoped_refptr<AsyncDecisionGuard<Decision>> guard,
           v8::Isolate* isolate, v8::Local<v8::Value> val) {
          v8::TryCatch resolve_try_catch(isolate);
          Decision parsed;
          if (gin::Converter<Decision>::FromV8(isolate, val, &parsed) &&
              !resolve_try_catch.HasCaught()) {
            guard->Finish(std::move(parsed));
          } else {
            guard->Finish(std::nullopt);
          }
        },
        guard, isolate);

    auto reject_cb = base::BindOnce(
        [](scoped_refptr<AsyncDecisionGuard<Decision>> guard,
           v8::Local<v8::Value> /*reason*/) { guard->Finish(std::nullopt); },
        guard);

    v8::Local<v8::Value> resolve_fn =
        gin::ConvertToV8(isolate, std::move(resolve_cb));
    v8::Local<v8::Value> reject_fn =
        gin::ConvertToV8(isolate, std::move(reject_cb));
    if (!resolve_fn->IsFunction() || !reject_fn->IsFunction()) {
      guard->Finish(std::nullopt);
      return;
    }

    if (promise
            ->Then(context, resolve_fn.As<v8::Function>(),
                   reject_fn.As<v8::Function>())
            .IsEmpty() ||
        try_catch.HasCaught()) {
      guard->Finish(std::nullopt);
    }
    return;
  }

  v8::Local<v8::Context> context = isolate->GetCurrentContext();
  if (result->IsObject()) {
    context =
        result.As<v8::Object>()->GetCreationContext(isolate).FromMaybe(context);
  }
  if (context.IsEmpty()) {
    guard->Finish(std::nullopt);
    return;
  }
  v8::Context::Scope context_scope(context);
  Decision parsed;
  if (gin::Converter<Decision>::FromV8(isolate, result, &parsed) &&
      !try_catch.HasCaught()) {
    guard->Finish(std::move(parsed));
  } else {
    guard->Finish(std::nullopt);
  }
}

}  // namespace electron::browser_apis

#endif  // ELECTRON_SHELL_BROWSER_ASYNC_DECISION_HELPER_H_
