// Copyright (c) 2019 Slack Technologies, Inc.
// Use of this source code is governed by the MIT license that can be
// found in the LICENSE file.

#ifndef ELECTRON_SHELL_BROWSER_API_ELECTRON_API_EXTENSIONS_H_
#define ELECTRON_SHELL_BROWSER_API_ELECTRON_API_EXTENSIONS_H_

#include <optional>
#include <string>

#include "base/files/file_path.h"
#include "base/memory/raw_ptr.h"
#include "base/memory/weak_ptr.h"
#include "extensions/browser/extension_registry_observer.h"
#include "gin/wrappable.h"
#include "gin/per_isolate_data.h"
#include "shell/browser/event_emitter_mixin.h"
#include "v8/include/v8-value.h"

namespace gin {
class Arguments;
}

namespace electron {

class ElectronBrowserContext;

namespace api {

class WebContents;

class Extensions final : public gin::Wrappable<Extensions>,
                         public gin_helper::EventEmitterMixin<Extensions>,
                         private extensions::ExtensionRegistryObserver,
                         private gin::PerIsolateData::DisposeObserver {
 public:
  static Extensions* Create(v8::Isolate* isolate,
                            ElectronBrowserContext* browser_context);

  // gin::Wrappable
  static const gin::WrapperInfo kWrapperInfo;
  const gin::WrapperInfo* wrapper_info() const override;
  const char* GetHumanReadableName() const override;
  gin::ObjectTemplateBuilder GetObjectTemplateBuilder(
      v8::Isolate* isolate) override;
  const char* GetClassName() const { return "Extensions"; }

  // Make public for cppgc::MakeGarbageCollected.
  Extensions(v8::Isolate* isolate, ElectronBrowserContext* browser_context);
  ~Extensions() override;

  v8::Local<v8::Promise> LoadExtension(v8::Isolate* isolate,
                                       const base::FilePath& extension_path,
                                       gin::Arguments* args);
  v8::Local<v8::Promise> InstallCrx(v8::Isolate* isolate,
                                    const base::FilePath& crx_path);
  void RemoveExtension(const std::string& extension_id);
  v8::Local<v8::Promise> SetExtensionEnabled(v8::Isolate* isolate,
                                             const std::string& extension_id,
                                             bool enabled);
  bool IsExtensionEnabled(const std::string& extension_id);
  v8::Local<v8::Value> GetExtension(v8::Isolate* isolate,
                                    const std::string& extension_id);
  v8::Local<v8::Value> GetAllExtensions(v8::Isolate* isolate);
  v8::Local<v8::Value> GetPermissions(v8::Isolate* isolate,
                                      const std::string& extension_id);
  void SetBrowserDelegate(v8::Isolate* isolate,
                          v8::Local<v8::Value> delegate_val,
                          gin::Arguments* args);
  void RegisterTab(v8::Isolate* isolate,
                   WebContents* web_contents,
                   gin::Arguments* args);
  void UnregisterTab(WebContents* web_contents);
  v8::Local<v8::Value> GetActionState(v8::Isolate* isolate,
                                      const std::string& extension_id,
                                      gin::Arguments* args);
  v8::Local<v8::Promise> TriggerAction(v8::Isolate* isolate,
                                       const std::string& extension_id,
                                       int tab_id);

  // extensions::ExtensionRegistryObserver:
  void OnExtensionLoaded(content::BrowserContext* browser_context,
                         const extensions::Extension* extension) override;
  void OnExtensionReady(content::BrowserContext* browser_context,
                        const extensions::Extension* extension) override;
  void OnExtensionUnloaded(content::BrowserContext* browser_context,
                           const extensions::Extension* extension,
                           extensions::UnloadedExtensionReason reason) override;

  // gin::PerIsolateData::DisposeObserver:
  void OnBeforeDispose(v8::Isolate* isolate) override;
  void OnBeforeMicrotasksRunnerDispose(v8::Isolate* isolate) override;
  void OnDisposed() override;

  // disable copy
  Extensions(const Extensions&) = delete;
  Extensions& operator=(const Extensions&) = delete;

 private:
  ElectronBrowserContext* browser_context() const {
    return browser_context_.get();
  }

  raw_ptr<v8::Isolate> isolate_ = nullptr;
  base::WeakPtr<ElectronBrowserContext> browser_context_;
};

}  // namespace api

}  // namespace electron

#endif  // ELECTRON_SHELL_BROWSER_API_ELECTRON_API_EXTENSIONS_H_
