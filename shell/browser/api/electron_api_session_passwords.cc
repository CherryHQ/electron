// Copyright (c) 2026 Cherry Studio.
// Use of this source code is governed by the MIT license that can be
// found in the LICENSE file.

#include "shell/browser/api/electron_api_session_passwords.h"

#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "base/functional/bind.h"
#include "gin/arguments.h"
#include "gin/converter.h"
#include "gin/object_template_builder.h"
#include "shell/browser/electron_browser_context.h"
#include "shell/browser/passwords/electron_password_store.h"
#include "shell/common/gin_converters/std_converter.h"
#include "shell/common/gin_helper/dictionary.h"
#include "shell/common/gin_helper/promise.h"
#include "shell/common/gin_helper/wrappable_pointer_tags.h"
#include "v8/include/cppgc/allocation.h"
#include "v8/include/v8-cppgc.h"

namespace gin {

template <>
struct Converter<electron::passwords::CredentialSummary> {
  static v8::Local<v8::Value> ToV8(
      v8::Isolate* isolate,
      const electron::passwords::CredentialSummary& val) {
    auto dict = gin_helper::Dictionary::CreateEmpty(isolate);
    dict.Set("id", val.id);
    dict.Set("origin", val.origin);
    dict.Set("username", val.username);
    if (!val.display_name.empty())
      dict.Set("displayName", val.display_name);
    dict.Set("createdAt", val.created_at);
    if (val.last_used_at)
      dict.Set("lastUsedAt", *val.last_used_at);
    dict.Set("blockedByUser", val.blocked_by_user);
    return dict.GetHandle();
  }
};

template <>
struct Converter<electron::passwords::CredentialSecret> {
  static v8::Local<v8::Value> ToV8(
      v8::Isolate* isolate,
      const electron::passwords::CredentialSecret& val) {
    auto dict = gin_helper::Dictionary::CreateEmpty(isolate);
    dict.Set("id", val.summary.id);
    dict.Set("origin", val.summary.origin);
    dict.Set("username", val.summary.username);
    if (!val.summary.display_name.empty())
      dict.Set("displayName", val.summary.display_name);
    dict.Set("createdAt", val.summary.created_at);
    if (val.summary.last_used_at)
      dict.Set("lastUsedAt", *val.summary.last_used_at);
    dict.Set("blockedByUser", val.summary.blocked_by_user);
    dict.Set("password", val.password);
    return dict.GetHandle();
  }
};

template <>
struct Converter<electron::passwords::PasswordImportResult> {
  static v8::Local<v8::Value> ToV8(
      v8::Isolate* isolate,
      const electron::passwords::PasswordImportResult& val) {
    auto dict = gin_helper::Dictionary::CreateEmpty(isolate);
    dict.Set("imported", val.imported);
    dict.Set("skipped", val.skipped);
    return dict.GetHandle();
  }
};

template <>
struct Converter<electron::passwords::PasswordImportEntry> {
  static bool FromV8(v8::Isolate* isolate,
                     v8::Local<v8::Value> val,
                     electron::passwords::PasswordImportEntry* out) {
    gin_helper::Dictionary dict;
    if (!ConvertFromV8(isolate, val, &dict))
      return false;
    if (!dict.Get("origin", &out->origin) ||
        !dict.Get("username", &out->username) ||
        !dict.Get("password", &out->password)) {
      return false;
    }
    dict.Get("displayName", &out->display_name);
    return true;
  }
};

}  // namespace gin

namespace electron::api {

gin::WrapperInfo SessionPasswords::kWrapperInfo =
    electron::MakeWrapperInfo(electron::kElectronSessionPasswords);

// static
SessionPasswords* SessionPasswords::Create(
    v8::Isolate* isolate,
    ElectronBrowserContext* browser_context) {
  return cppgc::MakeGarbageCollected<SessionPasswords>(
      isolate->GetCppHeap()->GetAllocationHandle(), browser_context);
}

SessionPasswords::SessionPasswords(ElectronBrowserContext* browser_context)
    : browser_context_(browser_context ? browser_context->GetWeakPtr()
                                       : nullptr) {}

SessionPasswords::~SessionPasswords() = default;

gin::ObjectTemplateBuilder SessionPasswords::GetObjectTemplateBuilder(
    v8::Isolate* isolate) {
  return gin_helper::EventEmitterMixin<
             SessionPasswords>::GetObjectTemplateBuilder(isolate)
      .SetMethod("enable", &SessionPasswords::Enable)
      .SetMethod("listSummaries", &SessionPasswords::ListSummaries)
      .SetMethod("getSecret", &SessionPasswords::GetSecret)
      .SetMethod("save", &SessionPasswords::Save)
      .SetMethod("remove", &SessionPasswords::Remove)
      .SetMethod("importEntries", &SessionPasswords::ImportEntries)
      .SetMethod("generatePassword", &SessionPasswords::GeneratePassword);
}

const gin::WrapperInfo* SessionPasswords::wrapper_info() const {
  return &kWrapperInfo;
}

const char* SessionPasswords::GetHumanReadableName() const {
  return "Electron / SessionPasswords";
}

void SessionPasswords::Enable() {
  if (auto* store =
          passwords::ElectronPasswordStore::Get(browser_context_.get())) {
    store->Enable();
  }
}

v8::Local<v8::Promise> SessionPasswords::ListSummaries(v8::Isolate* isolate,
                                                       gin::Arguments* args) {
  gin_helper::Promise<std::vector<passwords::CredentialSummary>> promise(
      isolate);
  v8::Local<v8::Promise> handle = promise.GetHandle();

  std::optional<std::string> origin_filter;
  gin_helper::Dictionary dict;
  if (args->GetNext(&dict)) {
    std::string origin;
    if (dict.Get("origin", &origin))
      origin_filter = std::move(origin);
  }

  auto* store = passwords::ElectronPasswordStore::Get(browser_context_.get());
  if (!store) {
    promise.Resolve(std::vector<passwords::CredentialSummary>{});
    return handle;
  }

  store->ListSummaries(
      std::move(origin_filter),
      base::BindOnce(
          [](gin_helper::Promise<std::vector<passwords::CredentialSummary>> p,
             base::expected<std::vector<passwords::CredentialSummary>,
                            std::string> items) {
            if (!items.has_value()) {
              p.RejectWithErrorMessage(items.error());
              return;
            }
            p.Resolve(std::move(*items));
          },
          std::move(promise)));
  return handle;
}

v8::Local<v8::Promise> SessionPasswords::GetSecret(v8::Isolate* isolate,
                                                   const std::string& id) {
  gin_helper::Promise<v8::Local<v8::Value>> promise(isolate);
  v8::Local<v8::Promise> handle = promise.GetHandle();

  auto* store = passwords::ElectronPasswordStore::Get(browser_context_.get());
  if (!store) {
    v8::HandleScope scope(isolate);
    v8::Local<v8::Context> ctx = promise.GetContext();
    if (!ctx.IsEmpty()) {
      v8::Context::Scope ctx_scope(ctx);
      promise.Resolve(v8::Null(isolate).As<v8::Value>());
    }
    return handle;
  }

  store->GetSecret(id,
                   base::BindOnce(
                       [](gin_helper::Promise<v8::Local<v8::Value>> p,
                          std::optional<passwords::CredentialSecret> secret) {
                         v8::Isolate* iso = p.isolate();
                         v8::HandleScope scope(iso);
                         v8::Local<v8::Context> ctx = p.GetContext();
                         if (ctx.IsEmpty())
                           return;
                         v8::Context::Scope ctx_scope(ctx);
                         if (!secret) {
                           p.Resolve(v8::Null(iso).As<v8::Value>());
                         } else {
                           p.Resolve(gin::ConvertToV8(iso, *secret));
                         }
                       },
                       std::move(promise)));
  return handle;
}

v8::Local<v8::Promise> SessionPasswords::Save(v8::Isolate* isolate,
                                              gin::Arguments* args) {
  gin_helper::Promise<passwords::CredentialSummary> promise(isolate);
  v8::Local<v8::Promise> handle = promise.GetHandle();

  gin_helper::Dictionary dict;
  if (!args->GetNext(&dict)) {
    promise.RejectWithErrorMessage("Save entry must be an object");
    return handle;
  }
  std::string origin;
  std::string username;
  std::string password;
  std::string display_name;
  if (!dict.Get("origin", &origin) || !dict.Get("password", &password)) {
    promise.RejectWithErrorMessage("Entry requires origin and password");
    return handle;
  }
  dict.Get("username", &username);
  dict.Get("displayName", &display_name);

  auto* store = passwords::ElectronPasswordStore::Get(browser_context_.get());
  if (!store) {
    promise.RejectWithErrorMessage("Password store unavailable");
    return handle;
  }

  store->Save(origin, username, password, display_name,
              base::BindOnce(
                  [](gin_helper::Promise<passwords::CredentialSummary> p,
                     std::optional<passwords::CredentialSummary> saved,
                     std::string error) {
                    if (!saved) {
                      p.RejectWithErrorMessage(error.empty() ? "Failed to save"
                                                             : error);
                      return;
                    }
                    p.Resolve(std::move(*saved));
                  },
                  std::move(promise)));
  return handle;
}

v8::Local<v8::Promise> SessionPasswords::Remove(v8::Isolate* isolate,
                                                const std::string& id) {
  gin_helper::Promise<void> promise(isolate);
  v8::Local<v8::Promise> handle = promise.GetHandle();

  auto* store = passwords::ElectronPasswordStore::Get(browser_context_.get());
  if (!store) {
    promise.Resolve();
    return handle;
  }

  store->Remove(
      id, base::BindOnce(
              [](gin_helper::Promise<void> p, passwords::RemoveResult result) {
                if (result == passwords::RemoveResult::kError) {
                  p.RejectWithErrorMessage("Failed to remove saved password");
                  return;
                }
                p.Resolve();
              },
              std::move(promise)));
  return handle;
}

v8::Local<v8::Promise> SessionPasswords::ImportEntries(v8::Isolate* isolate,
                                                       gin::Arguments* args) {
  gin_helper::Promise<passwords::PasswordImportResult> promise(isolate);
  v8::Local<v8::Promise> handle = promise.GetHandle();

  std::vector<passwords::PasswordImportEntry> entries;
  if (!args->GetNext(&entries)) {
    promise.RejectWithErrorMessage(
        "importEntries expects an array of credential entries");
    return handle;
  }

  auto* store = passwords::ElectronPasswordStore::Get(browser_context_.get());
  if (!store) {
    passwords::PasswordImportResult result;
    result.skipped = static_cast<int>(entries.size());
    promise.Resolve(result);
    return handle;
  }

  store->ImportEntries(
      std::move(entries),
      base::BindOnce(
          [](gin_helper::Promise<passwords::PasswordImportResult> p,
             passwords::PasswordImportResult result) { p.Resolve(result); },
          std::move(promise)));
  return handle;
}

std::string SessionPasswords::GeneratePassword(gin::Arguments* args) {
  int length = 20;
  args->GetNext(&length);
  return passwords::ElectronPasswordStore::GeneratePassword(length);
}

}  // namespace electron::api
