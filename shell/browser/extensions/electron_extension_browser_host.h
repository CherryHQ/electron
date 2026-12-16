// Copyright (c) 2026 Cherry Studio.
// Use of this source code is governed by the MIT license that can be
// found in the LICENSE file.

#ifndef ELECTRON_SHELL_BROWSER_EXTENSIONS_ELECTRON_EXTENSION_BROWSER_HOST_H_
#define ELECTRON_SHELL_BROWSER_EXTENSIONS_ELECTRON_EXTENSION_BROWSER_HOST_H_

#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "base/functional/callback.h"
#include "base/memory/raw_ptr.h"
#include "base/memory/weak_ptr.h"
#include "base/no_destructor.h"
#include "base/scoped_observation.h"
#include "base/values.h"
#include "components/keyed_service/content/browser_context_keyed_service_factory.h"
#include "components/keyed_service/core/keyed_service.h"
#include "extensions/browser/extension_registry.h"
#include "extensions/browser/extension_registry_observer.h"
#include "third_party/skia/include/core/SkColor.h"

namespace content {
class BrowserContext;
class WebContents;
}  // namespace content

namespace gfx {
class Image;
}  // namespace gfx

namespace extensions {

class Extension;

struct ExtensionTabMeta {
  int window_id = 1;
  int index = 0;
  bool active = false;
};

struct ExtensionActionState {
  ExtensionActionState();
  ExtensionActionState(const ExtensionActionState&);
  ExtensionActionState& operator=(const ExtensionActionState&);
  ExtensionActionState(ExtensionActionState&&);
  ExtensionActionState& operator=(ExtensionActionState&&);
  ~ExtensionActionState();

  std::string title;
  std::string badge_text;
  std::string badge_bg_color;
  std::string badge_text_color;
  bool enabled = true;
  std::string popup_url;
  std::string icon_data_url;
};

struct ExtensionPermissionsInfo {
  ExtensionPermissionsInfo();
  ExtensionPermissionsInfo(const ExtensionPermissionsInfo&);
  ExtensionPermissionsInfo& operator=(const ExtensionPermissionsInfo&);
  ExtensionPermissionsInfo(ExtensionPermissionsInfo&&);
  ExtensionPermissionsInfo& operator=(ExtensionPermissionsInfo&&);
  ~ExtensionPermissionsInfo();

  std::vector<std::string> apis;
  std::vector<std::string> hosts;
};

// Coordinates registered browser tabs (<webview> or WebContentsView), extension
// action state (backed by ExtensionActionManager), and JS host delegate
// callbacks for a single BrowserContext.
class ElectronExtensionBrowserHost : public KeyedService,
                                     public ExtensionRegistryObserver {
 public:
  using OnActionUpdatedCallback =
      base::RepeatingCallback<void(const std::string& extension_id,
                                   std::optional<int> tab_id,
                                   const ExtensionActionState& state)>;
  using CreateTabCallback = base::RepeatingCallback<void(
      const std::string& url,
      std::optional<int> window_id,
      bool active,
      base::OnceCallback<void(int tab_id, const std::string& error)> done)>;
  using CloseTabCallback = base::RepeatingCallback<void(
      int tab_id,
      base::OnceCallback<void(bool ok, const std::string& error)> done)>;
  using ActivateTabCallback = base::RepeatingCallback<void(
      int tab_id,
      base::OnceCallback<void(bool ok, const std::string& error)> done)>;

  struct BrowserDelegate {
    BrowserDelegate();
    BrowserDelegate(const BrowserDelegate&);
    BrowserDelegate& operator=(const BrowserDelegate&);
    BrowserDelegate(BrowserDelegate&&);
    BrowserDelegate& operator=(BrowserDelegate&&);
    ~BrowserDelegate();

    OnActionUpdatedCallback on_action_updated;
    CreateTabCallback create_tab;
    CloseTabCallback close_tab;
    ActivateTabCallback activate_tab;
  };

  explicit ElectronExtensionBrowserHost(
      content::BrowserContext* browser_context);
  ~ElectronExtensionBrowserHost() override;

  ElectronExtensionBrowserHost(const ElectronExtensionBrowserHost&) = delete;
  ElectronExtensionBrowserHost& operator=(const ElectronExtensionBrowserHost&) =
      delete;

  static ElectronExtensionBrowserHost* Get(
      content::BrowserContext* browser_context);
  static ElectronExtensionBrowserHost* FromBrowserContextIfExists(
      content::BrowserContext* browser_context);

  // KeyedService:
  void Shutdown() override;

  // ExtensionRegistryObserver:
  void OnExtensionLoaded(content::BrowserContext* browser_context,
                         const Extension* extension) override;
  void OnExtensionUnloaded(content::BrowserContext* browser_context,
                           const Extension* extension,
                           UnloadedExtensionReason reason) override;
  void OnExtensionUninstalled(content::BrowserContext* browser_context,
                              const Extension* extension,
                              UninstallReason reason) override;

  void SetBrowserDelegate(BrowserDelegate delegate);
  void ClearBrowserDelegate();
  const BrowserDelegate& delegate() const { return delegate_; }

  // Tab registry operations.
  void RegisterTab(content::WebContents* wc, const ExtensionTabMeta& meta);
  void UnregisterTab(content::WebContents* wc);
  void HandleTabDestroyed(content::WebContents* wc, int tab_id, int window_id);
  bool HasRegisteredTabs() const;
  bool IsTabIsolationEnabled() const;
  bool IsTabRegistered(content::WebContents* wc) const;
  std::optional<ExtensionTabMeta> GetTabMeta(content::WebContents* wc) const;
  content::WebContents* GetActiveTab() const;
  std::vector<content::WebContents*> GetRegisteredTabs() const;

  void NotifyTabUpdated(content::WebContents* wc,
                        const std::string& status,
                        const std::optional<std::string>& url,
                        const std::optional<std::string>& title);

  // Action queries & updates backed by Chromium ExtensionActionManager.
  ExtensionActionState GetActionState(const Extension* extension,
                                      int tab_id = -1);
  void SetActionTitle(const Extension* extension,
                      int tab_id,
                      const std::string& title);
  void SetActionPopup(const Extension* extension,
                      int tab_id,
                      const std::string& popup_url);
  void SetActionBadgeText(const Extension* extension,
                          int tab_id,
                          const std::optional<std::string>& text);
  void SetActionBadgeBackgroundColor(const Extension* extension,
                                     int tab_id,
                                     SkColor color);
  void SetActionBadgeTextColor(const Extension* extension,
                               int tab_id,
                               SkColor color);
  void SetActionEnabled(const Extension* extension, int tab_id, bool enabled);
  void SetActionIcon(const Extension* extension,
                     int tab_id,
                     const gfx::Image& image);

  void ClearTabState(int tab_id);
  void ClearExtensionState(const std::string& extension_id);

  // Returns popup URL if the action has a popup configured; otherwise
  // dispatches action.onClicked / browserAction.onClicked and returns nullopt.
  std::optional<std::string> TriggerAction(const Extension* extension,
                                           int tab_id);

  base::WeakPtr<ElectronExtensionBrowserHost> GetWeakPtr() {
    return weak_factory_.GetWeakPtr();
  }

 private:
  class TabObserver;

  struct ExtensionIconCache {
    ExtensionIconCache();
    ExtensionIconCache(const ExtensionIconCache&);
    ExtensionIconCache& operator=(const ExtensionIconCache&);
    ExtensionIconCache(ExtensionIconCache&&);
    ExtensionIconCache& operator=(ExtensionIconCache&&);
    ~ExtensionIconCache();

    bool default_icon_requested = false;
    bool default_icon_explicitly_set = false;
    uint64_t default_icon_generation = 0;
    std::string default_icon_data_url;
    std::map<int, std::string> per_tab_icon_data_urls;
  };

  void LoadDefaultIconAsync(const Extension* extension);
  void OnDefaultIconLoaded(const std::string& extension_id,
                           uint64_t generation,
                           const gfx::Image& image);
  void NotifyActionUpdated(const Extension* extension, int tab_id);
  base::DictValue BuildTabDict(content::WebContents* wc,
                               const Extension* extension) const;

  raw_ptr<content::BrowserContext> browser_context_;
  bool shutting_down_ = false;
  bool strict_tab_isolation_ = false;
  uint64_t next_icon_load_generation_ = 0;
  BrowserDelegate delegate_;
  std::map<content::WebContents*, std::unique_ptr<TabObserver>> tabs_;
  std::map<std::string, ExtensionIconCache> icon_caches_;
  base::ScopedObservation<ExtensionRegistry, ExtensionRegistryObserver>
      registry_observation_{this};

  base::WeakPtrFactory<ElectronExtensionBrowserHost> weak_factory_{this};
};

class ElectronExtensionBrowserHostFactory
    : public BrowserContextKeyedServiceFactory {
 public:
  static ElectronExtensionBrowserHost* GetForBrowserContext(
      content::BrowserContext* browser_context,
      bool create_if_missing);
  static ElectronExtensionBrowserHostFactory* GetInstance();

  ElectronExtensionBrowserHostFactory(
      const ElectronExtensionBrowserHostFactory&) = delete;
  ElectronExtensionBrowserHostFactory& operator=(
      const ElectronExtensionBrowserHostFactory&) = delete;

 private:
  friend base::NoDestructor<ElectronExtensionBrowserHostFactory>;

  ElectronExtensionBrowserHostFactory();
  ~ElectronExtensionBrowserHostFactory() override;

  // BrowserContextKeyedServiceFactory:
  std::unique_ptr<KeyedService> BuildServiceInstanceForBrowserContext(
      content::BrowserContext* browser_context) const override;
  content::BrowserContext* GetBrowserContextToUse(
      content::BrowserContext* browser_context) const override;
};

}  // namespace extensions

#endif  // ELECTRON_SHELL_BROWSER_EXTENSIONS_ELECTRON_EXTENSION_BROWSER_HOST_H_
