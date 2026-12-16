// Copyright (c) 2019 Slack Technologies, Inc.
// Use of this source code is governed by the MIT license that can be
// found in the LICENSE file.

#include "shell/browser/api/electron_api_extensions.h"

#include <memory>
#include <utility>
#include <vector>

#include "chrome/browser/browser_process.h"
#include "extensions/browser/extension_registry.h"
#include "extensions/browser/unloaded_extension_reason.h"
#include "extensions/common/permissions/permission_set.h"
#include "extensions/common/permissions/permissions_data.h"
#include "gin/arguments.h"
#include "gin/converter.h"
#include "gin/object_template_builder.h"
#include "gin/per_isolate_data.h"
#include "shell/browser/api/electron_api_web_contents.h"
#include "shell/browser/async_decision_helper.h"
#include "shell/browser/electron_browser_context.h"
#include "shell/browser/extensions/electron_extension_browser_host.h"
#include "shell/browser/extensions/electron_extension_system.h"
#include "shell/browser/javascript_environment.h"
#include "shell/common/gin_converters/callback_converter.h"
#include "shell/common/gin_converters/extension_converter.h"
#include "shell/common/gin_converters/file_path_converter.h"
#include "shell/common/gin_converters/gurl_converter.h"
#include "shell/common/gin_converters/std_converter.h"
#include "shell/common/gin_converters/value_converter.h"
#include "shell/common/gin_helper/dictionary.h"
#include "shell/common/gin_helper/promise.h"
#include "shell/common/gin_helper/wrappable_pointer_tags.h"
#include "shell/common/node_util.h"
#include "v8/include/cppgc/allocation.h"
#include "v8/include/v8-context.h"
#include "v8/include/v8-exception.h"
#include "v8/include/v8-locker.h"
#include "v8/include/v8-microtask-queue.h"
#include "v8/include/v8-persistent-handle.h"

namespace electron::api {

struct CreateTabJsDetails {
  std::string url;
  std::optional<int> window_id;
  bool active = true;
};

}  // namespace electron::api

namespace gin {

template <>
struct Converter<electron::api::CreateTabJsDetails> {
  static v8::Local<v8::Value> ToV8(
      v8::Isolate* isolate,
      const electron::api::CreateTabJsDetails& val) {
    auto dict = gin_helper::Dictionary::CreateEmpty(isolate);
    if (!val.url.empty())
      dict.Set("url", val.url);
    if (val.window_id)
      dict.Set("windowId", *val.window_id);
    dict.Set("active", val.active);
    return ConvertToV8(isolate, dict);
  }
};

}  // namespace gin

namespace electron::api {

namespace {

v8::Local<v8::Value> ActionStateToV8(
    v8::Isolate* isolate,
    const extensions::ExtensionActionState& state) {
  auto dict = gin_helper::Dictionary::CreateEmpty(isolate);
  dict.Set("title", state.title);
  dict.Set("badgeText", state.badge_text);
  dict.Set("badgeBgColor", state.badge_bg_color);
  dict.Set("badgeTextColor", state.badge_text_color);
  dict.Set("enabled", state.enabled);
  if (!state.popup_url.empty())
    dict.Set("popupUrl", state.popup_url);
  if (!state.icon_data_url.empty())
    dict.Set("iconDataUrl", state.icon_data_url);
  return gin::ConvertToV8(isolate, dict);
}

}  // namespace

const gin::WrapperInfo Extensions::kWrapperInfo =
    electron::MakeWrapperInfo(electron::kElectronExtensions);

Extensions::Extensions(v8::Isolate* isolate,
                       ElectronBrowserContext* browser_context)
    : isolate_(isolate),
      browser_context_(browser_context ? browser_context->GetWeakPtr()
                                       : nullptr) {
  if (isolate_) {
    if (auto* data = gin::PerIsolateData::From(isolate_))
      data->AddDisposeObserver(this);
  }
  if (browser_context_)
    extensions::ExtensionRegistry::Get(browser_context_.get())
        ->AddObserver(this);
}

Extensions::~Extensions() {
  if (isolate_) {
    if (auto* data = gin::PerIsolateData::From(isolate_))
      data->RemoveDisposeObserver(this);
    isolate_ = nullptr;
  }
  if (browser_context_) {
    if (auto* host = extensions::ElectronExtensionBrowserHost::
            FromBrowserContextIfExists(browser_context_.get())) {
      host->ClearBrowserDelegate();
    }
    if (auto* registry =
            extensions::ExtensionRegistry::Get(browser_context_.get())) {
      registry->RemoveObserver(this);
    }
  }
}

void Extensions::OnBeforeDispose(v8::Isolate* isolate) {
  if (isolate_ == isolate) {
    if (auto* data = gin::PerIsolateData::From(isolate))
      data->RemoveDisposeObserver(this);
    isolate_ = nullptr;
  }
  if (browser_context_) {
    if (auto* host = extensions::ElectronExtensionBrowserHost::
            FromBrowserContextIfExists(browser_context_.get())) {
      host->ClearBrowserDelegate();
    }
  }
}

void Extensions::OnBeforeMicrotasksRunnerDispose(v8::Isolate* isolate) {
  OnBeforeDispose(isolate);
}

void Extensions::OnDisposed() {
  isolate_ = nullptr;
}

// static
Extensions* Extensions::Create(v8::Isolate* isolate,
                               ElectronBrowserContext* browser_context) {
  return cppgc::MakeGarbageCollected<Extensions>(
      isolate->GetCppHeap()->GetAllocationHandle(), isolate, browser_context);
}

v8::Local<v8::Promise> Extensions::LoadExtension(
    v8::Isolate* isolate,
    const base::FilePath& extension_path,
    gin::Arguments* args) {
  gin_helper::Promise<const extensions::Extension*> promise(isolate);
  v8::Local<v8::Promise> handle = promise.GetHandle();

  if (!extension_path.IsAbsolute()) {
    promise.RejectWithErrorMessage(
        "The path to the extension in 'loadExtension' must be absolute");
    return handle;
  }

  if (browser_context()->IsOffTheRecord()) {
    promise.RejectWithErrorMessage(
        "Extensions cannot be loaded in a temporary session");
    return handle;
  }

  int load_flags = extensions::Extension::FOLLOW_SYMLINKS_ANYWHERE;
  gin_helper::Dictionary options;
  if (args->GetNext(&options)) {
    bool allowFileAccess = false;
    options.Get("allowFileAccess", &allowFileAccess);
    if (allowFileAccess)
      load_flags |= extensions::Extension::ALLOW_FILE_ACCESS;
  }

  auto* extension_system = static_cast<extensions::ElectronExtensionSystem*>(
      extensions::ExtensionSystem::Get(browser_context()));
  extension_system->LoadExtension(
      extension_path, load_flags,
      base::BindOnce(
          [](gin_helper::Promise<const extensions::Extension*> promise,
             const extensions::Extension* extension,
             const std::string& error_msg) {
            if (extension) {
              if (!error_msg.empty())
                util::EmitWarning(promise.isolate(), error_msg,
                                  "ExtensionLoadWarning");
              promise.Resolve(extension);
            } else {
              promise.RejectWithErrorMessage(error_msg);
            }
          },
          std::move(promise)));

  return handle;
}

v8::Local<v8::Promise> Extensions::InstallCrx(v8::Isolate* isolate,
                                              const base::FilePath& crx_path) {
  gin_helper::Promise<const extensions::Extension*> promise(isolate);
  v8::Local<v8::Promise> handle = promise.GetHandle();

  if (!crx_path.IsAbsolute()) {
    promise.RejectWithErrorMessage(
        "The path to the archive in 'installCrx' must be absolute");
    return handle;
  }

  if (browser_context()->IsOffTheRecord()) {
    promise.RejectWithErrorMessage(
        "Extensions cannot be installed in a temporary session");
    return handle;
  }

  auto* extension_system = static_cast<extensions::ElectronExtensionSystem*>(
      extensions::ExtensionSystem::Get(browser_context()));
  extension_system->InstallCrx(
      crx_path,
      base::BindOnce(
          [](gin_helper::Promise<const extensions::Extension*> promise,
             const extensions::Extension* extension,
             const std::string& error_msg) {
            if (extension) {
              if (!error_msg.empty())
                util::EmitWarning(promise.isolate(), error_msg,
                                  "ExtensionLoadWarning");
              promise.Resolve(extension);
            } else {
              promise.RejectWithErrorMessage(error_msg);
            }
          },
          std::move(promise)));

  return handle;
}

void Extensions::RemoveExtension(const std::string& extension_id) {
  if (browser_context()->IsOffTheRecord())
    return;
  auto* extension_system = static_cast<extensions::ElectronExtensionSystem*>(
      extensions::ExtensionSystem::Get(browser_context()));
  extension_system->RemoveExtension(extension_id);
}

v8::Local<v8::Promise> Extensions::SetExtensionEnabled(
    v8::Isolate* isolate,
    const std::string& extension_id,
    bool enabled) {
  gin_helper::Promise<void> promise(isolate);
  v8::Local<v8::Promise> handle = promise.GetHandle();

  if (browser_context()->IsOffTheRecord()) {
    promise.RejectWithErrorMessage(
        "Extensions cannot be enabled or disabled in a temporary session");
    return handle;
  }

  auto* extension_system = static_cast<extensions::ElectronExtensionSystem*>(
      extensions::ExtensionSystem::Get(browser_context()));
  if (!extension_system->SetExtensionEnabled(extension_id, enabled)) {
    promise.RejectWithErrorMessage("Extension not found or protected");
    return handle;
  }

  promise.Resolve();
  return handle;
}

bool Extensions::IsExtensionEnabled(const std::string& extension_id) {
  auto* extension_system = static_cast<extensions::ElectronExtensionSystem*>(
      extensions::ExtensionSystem::Get(browser_context()));
  return extension_system->IsExtensionEnabled(extension_id);
}

v8::Local<v8::Value> Extensions::GetExtension(v8::Isolate* isolate,
                                              const std::string& extension_id) {
  auto* registry = extensions::ExtensionRegistry::Get(browser_context());
  const extensions::Extension* extension =
      registry->GetInstalledExtension(extension_id);
  if (extension) {
    return gin::ConvertToV8(isolate, extension);
  } else {
    return v8::Null(isolate);
  }
}

v8::Local<v8::Value> Extensions::GetAllExtensions(v8::Isolate* isolate) {
  auto* registry = extensions::ExtensionRegistry::Get(browser_context());
  const extensions::ExtensionSet extensions =
      registry->GenerateInstalledExtensionsSet();
  std::vector<const extensions::Extension*> extensions_vector;
  for (const auto& extension : extensions) {
    if (extension->location() !=
        extensions::mojom::ManifestLocation::kComponent)
      extensions_vector.emplace_back(extension.get());
  }
  return gin::ConvertToV8(isolate, extensions_vector);
}

v8::Local<v8::Value> Extensions::GetPermissions(
    v8::Isolate* isolate,
    const std::string& extension_id) {
  auto* registry = extensions::ExtensionRegistry::Get(browser_context());
  const extensions::Extension* extension =
      registry->GetInstalledExtension(extension_id);
  if (!extension)
    return v8::Null(isolate);

  const extensions::PermissionSet& perms =
      extension->permissions_data()->active_permissions();
  std::vector<std::string> apis;
  for (const auto* api_perm : perms.apis()) {
    if (api_perm && api_perm->name())
      apis.emplace_back(api_perm->name());
  }
  std::vector<std::string> hosts = perms.explicit_hosts().ToStringVector();

  auto dict = gin_helper::Dictionary::CreateEmpty(isolate);
  dict.Set("apis", apis);
  dict.Set("hosts", hosts);
  return gin::ConvertToV8(isolate, dict);
}

void Extensions::SetBrowserDelegate(v8::Isolate* isolate,
                                    v8::Local<v8::Value> delegate_val,
                                    gin::Arguments* args) {
  auto* host = extensions::ElectronExtensionBrowserHost::Get(browser_context());
  if (!host)
    return;

  if (delegate_val.IsEmpty() || delegate_val->IsNull() ||
      delegate_val->IsUndefined()) {
    host->ClearBrowserDelegate();
    return;
  }

  gin_helper::Dictionary dict;
  if (!gin::ConvertFromV8(isolate, delegate_val, &dict)) {
    args->ThrowTypeError("Browser delegate must be an object or null");
    return;
  }

  extensions::ElectronExtensionBrowserHost::BrowserDelegate delegate;
  using ActionUpdatedJsFn = base::RepeatingCallback<void(
      const std::string&, v8::Local<v8::Value>, v8::Local<v8::Value>)>;
  ActionUpdatedJsFn action_updated_js;
  if (dict.Get("onActionUpdated", &action_updated_js) && action_updated_js) {
    delegate.on_action_updated = base::BindRepeating(
        [](const ActionUpdatedJsFn& js_cb, v8::Global<v8::Context>* global_ctx,
           const std::string& ext_id, std::optional<int> tab_id,
           const extensions::ExtensionActionState& state) {
          v8::Isolate* v8_isolate = JavascriptEnvironment::GetIsolate();
          if (!global_ctx || global_ctx->IsEmpty())
            return;
          v8::Locker locker(v8_isolate);
          v8::HandleScope scope(v8_isolate);
          v8::Local<v8::Context> context = global_ctx->Get(v8_isolate);
          if (context.IsEmpty())
            return;
          v8::Context::Scope context_scope(context);
          v8::TryCatch try_catch(v8_isolate);
          v8::Local<v8::Value> tab_val =
              tab_id ? gin::ConvertToV8(v8_isolate, *tab_id)
                     : v8::Null(v8_isolate).As<v8::Value>();
          v8::Local<v8::Value> state_val = ActionStateToV8(v8_isolate, state);
          js_cb.Run(ext_id, tab_val, state_val);
        },
        std::move(action_updated_js),
        base::Owned(std::make_unique<v8::Global<v8::Context>>(
            isolate, isolate->GetCurrentContext())));
  }

  using CreateTabJsFn =
      base::RepeatingCallback<v8::Local<v8::Value>(const CreateTabJsDetails&)>;
  CreateTabJsFn create_tab_js;
  if (dict.Get("createTab", &create_tab_js) && create_tab_js) {
    delegate.create_tab = base::BindRepeating(
        [](const CreateTabJsFn& js_cb, const std::string& url,
           std::optional<int> window_id, bool active,
           base::OnceCallback<void(int tab_id, const std::string& error)>
               done) {
          CreateTabJsDetails details{url, window_id, active};
          browser_apis::InvokeAsyncDecisionHandler<CreateTabJsDetails, int>(
              js_cb, details,
              base::BindOnce(
                  [](base::OnceCallback<void(int, const std::string&)> cb,
                     std::optional<int> tab_id) {
                    if (tab_id && *tab_id > 0) {
                      std::move(cb).Run(*tab_id, std::string());
                    } else {
                      std::move(cb).Run(-1, "Failed to create tab");
                    }
                  },
                  std::move(done)));
        },
        std::move(create_tab_js));
  }

  using TabIdJsFn = base::RepeatingCallback<v8::Local<v8::Value>(const int&)>;
  TabIdJsFn close_tab_js;
  if (dict.Get("closeTab", &close_tab_js) && close_tab_js) {
    delegate.close_tab = base::BindRepeating(
        [](const TabIdJsFn& js_cb, int tab_id,
           base::OnceCallback<void(bool, const std::string&)> done) {
          browser_apis::InvokeAsyncDecisionHandler<int, bool>(
              js_cb, tab_id,
              base::BindOnce(
                  [](base::OnceCallback<void(bool, const std::string&)> cb,
                     std::optional<bool> ok) {
                    bool succeeded = ok.value_or(false);
                    std::move(cb).Run(succeeded, succeeded
                                                     ? std::string()
                                                     : "Failed to close tab");
                  },
                  std::move(done)));
        },
        std::move(close_tab_js));
  }

  TabIdJsFn activate_tab_js;
  if (dict.Get("activateTab", &activate_tab_js) && activate_tab_js) {
    delegate.activate_tab = base::BindRepeating(
        [](const TabIdJsFn& js_cb, int tab_id,
           base::OnceCallback<void(bool, const std::string&)> done) {
          browser_apis::InvokeAsyncDecisionHandler<int, bool>(
              js_cb, tab_id,
              base::BindOnce(
                  [](base::OnceCallback<void(bool, const std::string&)> cb,
                     std::optional<bool> ok) {
                    bool succeeded = ok.value_or(false);
                    std::move(cb).Run(
                        succeeded,
                        succeeded ? std::string() : "Failed to activate tab");
                  },
                  std::move(done)));
        },
        std::move(activate_tab_js));
  }

  host->SetBrowserDelegate(std::move(delegate));
}

void Extensions::RegisterTab(v8::Isolate* isolate,
                             WebContents* web_contents,
                             gin::Arguments* args) {
  if (!web_contents || !web_contents->web_contents()) {
    args->ThrowTypeError("Expected a valid WebContents instance");
    return;
  }
  if (web_contents->web_contents()->GetBrowserContext() != browser_context()) {
    args->ThrowTypeError("WebContents does not belong to this session");
    return;
  }
  extensions::ExtensionTabMeta meta;
  gin_helper::Dictionary options;
  if (args->GetNext(&options)) {
    options.Get("windowId", &meta.window_id);
    options.Get("index", &meta.index);
    options.Get("active", &meta.active);
    if (meta.window_id < 0 || meta.index < 0) {
      args->ThrowTypeError("Tab windowId and index must be non-negative");
      return;
    }
  }
  if (auto* host =
          extensions::ElectronExtensionBrowserHost::Get(browser_context())) {
    host->RegisterTab(web_contents->web_contents(), meta);
  }
}

void Extensions::UnregisterTab(WebContents* web_contents) {
  if (!web_contents || !web_contents->web_contents())
    return;
  if (auto* host =
          extensions::ElectronExtensionBrowserHost::FromBrowserContextIfExists(
              browser_context())) {
    host->UnregisterTab(web_contents->web_contents());
  }
}

v8::Local<v8::Value> Extensions::GetActionState(v8::Isolate* isolate,
                                                const std::string& extension_id,
                                                gin::Arguments* args) {
  auto* registry = extensions::ExtensionRegistry::Get(browser_context());
  const extensions::Extension* extension =
      registry->GetInstalledExtension(extension_id);
  auto* host = extensions::ElectronExtensionBrowserHost::Get(browser_context());
  if (!extension || !host)
    return v8::Null(isolate);

  int tab_id = -1;
  args->GetNext(&tab_id);
  return ActionStateToV8(isolate, host->GetActionState(extension, tab_id));
}

v8::Local<v8::Promise> Extensions::TriggerAction(
    v8::Isolate* isolate,
    const std::string& extension_id,
    int tab_id) {
  gin_helper::Promise<v8::Local<v8::Value>> promise(isolate);
  v8::Local<v8::Promise> handle = promise.GetHandle();

  auto* registry = extensions::ExtensionRegistry::Get(browser_context());
  const extensions::Extension* extension =
      registry->GetInstalledExtension(extension_id);
  auto* host = extensions::ElectronExtensionBrowserHost::Get(browser_context());
  if (!extension || !host) {
    promise.RejectWithErrorMessage("Extension not found");
    return handle;
  }

  std::optional<std::string> popup_url = host->TriggerAction(extension, tab_id);
  auto dict = gin_helper::Dictionary::CreateEmpty(isolate);
  if (popup_url)
    dict.Set("popupUrl", *popup_url);
  promise.Resolve(gin::ConvertToV8(isolate, dict));
  return handle;
}

void Extensions::OnExtensionLoaded(content::BrowserContext* browser_context,
                                   const extensions::Extension* extension) {
  Emit("extension-loaded", extension);
}

void Extensions::OnExtensionUnloaded(
    content::BrowserContext* browser_context,
    const extensions::Extension* extension,
    extensions::UnloadedExtensionReason reason) {
  if (reason == extensions::UnloadedExtensionReason::UNINSTALL) {
    if (auto* host = extensions::ElectronExtensionBrowserHost::
            FromBrowserContextIfExists(browser_context)) {
      host->ClearExtensionState(extension->id());
    }
  }
  Emit("extension-unloaded", extension);
}

void Extensions::OnExtensionReady(content::BrowserContext* browser_context,
                                  const extensions::Extension* extension) {
  Emit("extension-ready", extension);
}

// static
gin::ObjectTemplateBuilder Extensions::GetObjectTemplateBuilder(
    v8::Isolate* isolate) {
  return gin_helper::EventEmitterMixin<Extensions>::GetObjectTemplateBuilder(
             isolate)
      .SetMethod("loadExtension", &Extensions::LoadExtension)
      .SetMethod("installCrx", &Extensions::InstallCrx)
      .SetMethod("removeExtension", &Extensions::RemoveExtension)
      .SetMethod("setExtensionEnabled", &Extensions::SetExtensionEnabled)
      .SetMethod("isExtensionEnabled", &Extensions::IsExtensionEnabled)
      .SetMethod("getExtension", &Extensions::GetExtension)
      .SetMethod("getAllExtensions", &Extensions::GetAllExtensions)
      .SetMethod("getPermissions", &Extensions::GetPermissions)
      .SetMethod("setBrowserDelegate", &Extensions::SetBrowserDelegate)
      .SetMethod("registerTab", &Extensions::RegisterTab)
      .SetMethod("unregisterTab", &Extensions::UnregisterTab)
      .SetMethod("getActionState", &Extensions::GetActionState)
      .SetMethod("triggerAction", &Extensions::TriggerAction);
}

const gin::WrapperInfo* Extensions::wrapper_info() const {
  return &kWrapperInfo;
}

const char* Extensions::GetHumanReadableName() const {
  return "Electron / Extensions";
}

}  // namespace electron::api
