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
#include "content/public/browser/browser_thread.h"
#include "gin/converter.h"
#include "shell/browser/javascript_environment.h"
#include "shell/common/gin_converters/callback_converter.h"
#include "v8/include/v8-context.h"
#include "v8/include/v8-function.h"
#include "v8/include/v8-isolate.h"
#include "v8/include/v8-local-handle.h"
#include "v8/include/v8-microtask-queue.h"
#include "v8/include/v8-promise.h"

namespace electron::browser_apis {

template <typename Decision>
class AsyncDecisionGuard
    : public base::RefCounted<AsyncDecisionGuard<Decision>> {
 public:
  explicit AsyncDecisionGuard(
      base::OnceCallback<void(std::optional<Decision>)> callback)
      : callback_(std::move(callback)) {}

  void Finish(std::optional<Decision> decision) {
    if (!callback_)
      return;
    auto cb = std::move(callback_);
    std::move(cb).Run(std::move(decision));
  }

 private:
  friend class base::RefCounted<AsyncDecisionGuard<Decision>>;
  ~AsyncDecisionGuard() {
    if (callback_)
      std::move(callback_).Run(std::nullopt);
  }

  base::OnceCallback<void(std::optional<Decision>)> callback_;
};

// Invokes a JS decision callback that returns either Decision directly or a
// Promise<Decision>, guaranteeing |on_complete| is called once on the UI
// thread (with std::nullopt on rejection, conversion failure, or teardown).
template <typename Details, typename Decision>
void InvokeAsyncDecisionHandler(
    const base::RepeatingCallback<v8::Local<v8::Value>(const Details&)>&
        handler,
    const Details& details,
    base::OnceCallback<void(std::optional<Decision>)> on_complete) {
  DCHECK_CURRENTLY_ON(content::BrowserThread::UI);
  v8::Isolate* isolate = JavascriptEnvironment::GetIsolate();
  if (!isolate || !handler) {
    std::move(on_complete).Run(std::nullopt);
    return;
  }

  auto guard =
      base::MakeRefCounted<AsyncDecisionGuard<Decision>>(std::move(on_complete));

  v8::HandleScope handle_scope(isolate);
  v8::Local<v8::Value> result = handler.Run(details);
  if (result.IsEmpty()) {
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
          Decision parsed;
          if (gin::Converter<Decision>::FromV8(isolate, val, &parsed)) {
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
            .IsEmpty()) {
      guard->Finish(std::nullopt);
    }
    return;
  }

  v8::Local<v8::Context> context = isolate->GetCurrentContext();
  if (result->IsObject()) {
    context = result.As<v8::Object>()->GetCreationContext(isolate).FromMaybe(
        context);
  }
  if (context.IsEmpty()) {
    guard->Finish(std::nullopt);
    return;
  }
  v8::Context::Scope context_scope(context);
  Decision parsed;
  if (gin::Converter<Decision>::FromV8(isolate, result, &parsed)) {
    guard->Finish(std::move(parsed));
  } else {
    guard->Finish(std::nullopt);
  }
}

}  // namespace electron::browser_apis

#endif  // ELECTRON_SHELL_BROWSER_ASYNC_DECISION_HELPER_H_
