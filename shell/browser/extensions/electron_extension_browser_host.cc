// Copyright (c) 2026 Cherry Studio.
// Use of this source code is governed by the MIT license that can be
// found in the LICENSE file.

#include "shell/browser/extensions/electron_extension_browser_host.h"

#include <algorithm>
#include <tuple>
#include <utility>

#include "base/base64.h"
#include "base/functional/bind.h"
#include "base/strings/strcat.h"
#include "base/strings/string_util.h"
#include "base/strings/stringprintf.h"
#include "base/strings/utf_string_conversions.h"
#include "components/keyed_service/content/browser_context_dependency_manager.h"
#include "content/public/browser/browser_context.h"
#include "content/public/browser/navigation_handle.h"
#include "content/public/browser/web_contents.h"
#include "content/public/browser/web_contents_observer.h"
#include "extensions/browser/event_router.h"
#include "extensions/browser/event_router_factory.h"
#include "extensions/browser/extension_action.h"
#include "extensions/browser/extension_action_manager.h"
#include "extensions/browser/extension_event_histogram_value.h"
#include "extensions/browser/extension_registry.h"
#include "extensions/browser/extension_registry_factory.h"
#include "extensions/browser/image_loader.h"
#include "extensions/browser/image_loader_factory.h"
#include "extensions/browser/permissions/active_tab_permission_granter.h"
#include "extensions/browser/unloaded_extension_reason.h"
#include "extensions/common/api/extension_action/action_info.h"
#include "extensions/common/constants.h"
#include "extensions/common/extension.h"
#include "extensions/common/extension_resource.h"
#include "extensions/common/icons/extension_icon_set.h"
#include "extensions/common/manifest_handlers/icons_handler.h"
#include "extensions/common/permissions/permissions_data.h"
#include "shell/browser/api/electron_api_web_contents.h"
#include "shell/browser/extensions/electron_extension_tab_util.h"
#include "shell/browser/extensions/electron_extension_web_contents_observer.h"
#include "third_party/skia/include/core/SkBitmap.h"
#include "ui/gfx/codec/png_codec.h"
#include "ui/gfx/geometry/size.h"
#include "ui/gfx/image/image.h"
#include "url/gurl.h"

namespace extensions {

namespace {

constexpr size_t kMaxActionTitleBytes = 1024;
constexpr size_t kMaxBadgeTextBytes = 256;

bool CanExposeTabUrls(const Extension* extension, int tab_id, const GURL& url) {
  if (!extension)
    return false;
  return extension->permissions_data()->HasAPIPermissionForTab(
             tab_id, mojom::APIPermissionID::kTab) ||
         extension->permissions_data()->HasHostPermission(url);
}

std::string SkColorToCssRgba(SkColor color) {
  return base::StringPrintf("rgba(%d, %d, %d, %.3f)", SkColorGetR(color),
                            SkColorGetG(color), SkColorGetB(color),
                            SkColorGetA(color) / 255.0);
}

std::string EncodeImageToPngDataUrl(const gfx::Image& image) {
  if (image.IsEmpty())
    return {};
  SkBitmap bitmap = image.AsBitmap();
  if (bitmap.isNull() || bitmap.empty())
    return {};
  std::optional<std::vector<uint8_t>> png =
      gfx::PNGCodec::EncodeBGRASkBitmap(bitmap, false);
  if (!png || png->empty())
    return {};
  return base::StrCat({"data:image/png;base64,", base::Base64Encode(*png)});
}

ActiveTabPermissionGranter* EnsureActiveTabPermissionGranter(
    content::WebContents* web_contents,
    int tab_id) {
  if (!web_contents || tab_id == extension_misc::kUnknownTabId || tab_id < 0)
    return nullptr;
  content::BrowserContext* browser_context = web_contents->GetBrowserContext();
  if (!browser_context)
    return nullptr;
  ElectronExtensionWebContentsObserver::CreateForWebContents(web_contents);
  if (auto* observer =
          ElectronExtensionWebContentsObserver::FromWebContents(web_contents)) {
    observer->SyncTabIdToAllFrames();
  }
  if (auto* granter =
          ActiveTabPermissionGranter::FromWebContents(web_contents)) {
    return granter;
  }
  ActiveTabPermissionGranter::CreateForWebContents(web_contents, tab_id,
                                                   browser_context);
  return ActiveTabPermissionGranter::FromWebContents(web_contents);
}

}  // namespace

ExtensionActionState::ExtensionActionState() = default;
ExtensionActionState::ExtensionActionState(const ExtensionActionState&) =
    default;
ExtensionActionState& ExtensionActionState::operator=(
    const ExtensionActionState&) = default;
ExtensionActionState::ExtensionActionState(ExtensionActionState&&) = default;
ExtensionActionState& ExtensionActionState::operator=(ExtensionActionState&&) =
    default;
ExtensionActionState::~ExtensionActionState() = default;

ExtensionPermissionsInfo::ExtensionPermissionsInfo() = default;
ExtensionPermissionsInfo::ExtensionPermissionsInfo(
    const ExtensionPermissionsInfo&) = default;
ExtensionPermissionsInfo& ExtensionPermissionsInfo::operator=(
    const ExtensionPermissionsInfo&) = default;
ExtensionPermissionsInfo::ExtensionPermissionsInfo(ExtensionPermissionsInfo&&) =
    default;
ExtensionPermissionsInfo& ExtensionPermissionsInfo::operator=(
    ExtensionPermissionsInfo&&) = default;
ExtensionPermissionsInfo::~ExtensionPermissionsInfo() = default;

ElectronExtensionBrowserHost::BrowserDelegate::BrowserDelegate() = default;
ElectronExtensionBrowserHost::BrowserDelegate::BrowserDelegate(
    const BrowserDelegate&) = default;
ElectronExtensionBrowserHost::BrowserDelegate&
ElectronExtensionBrowserHost::BrowserDelegate::operator=(
    const BrowserDelegate&) = default;
ElectronExtensionBrowserHost::BrowserDelegate::BrowserDelegate(
    BrowserDelegate&&) = default;
ElectronExtensionBrowserHost::BrowserDelegate&
ElectronExtensionBrowserHost::BrowserDelegate::operator=(BrowserDelegate&&) =
    default;
ElectronExtensionBrowserHost::BrowserDelegate::~BrowserDelegate() = default;

ElectronExtensionBrowserHost::ExtensionIconCache::ExtensionIconCache() =
    default;
ElectronExtensionBrowserHost::ExtensionIconCache::ExtensionIconCache(
    const ExtensionIconCache&) = default;
ElectronExtensionBrowserHost::ExtensionIconCache&
ElectronExtensionBrowserHost::ExtensionIconCache::operator=(
    const ExtensionIconCache&) = default;
ElectronExtensionBrowserHost::ExtensionIconCache::ExtensionIconCache(
    ExtensionIconCache&&) = default;
ElectronExtensionBrowserHost::ExtensionIconCache&
ElectronExtensionBrowserHost::ExtensionIconCache::operator=(
    ExtensionIconCache&&) = default;
ElectronExtensionBrowserHost::ExtensionIconCache::~ExtensionIconCache() =
    default;

class ElectronExtensionBrowserHost::TabObserver
    : public content::WebContentsObserver {
 public:
  TabObserver(ElectronExtensionBrowserHost* host,
              content::WebContents* wc,
              const ExtensionTabMeta& meta)
      : content::WebContentsObserver(wc), host_(host), meta_(meta) {
    if (auto* api_wc = electron::api::WebContents::From(wc)) {
      cached_tab_id_ = api_wc->ID();
    }
  }
  ~TabObserver() override = default;

  ExtensionTabMeta meta() const { return meta_; }
  void set_meta(const ExtensionTabMeta& meta) { meta_ = meta; }

  // content::WebContentsObserver:
  void DidFinishNavigation(
      content::NavigationHandle* navigation_handle) override {
    if (!navigation_handle || !navigation_handle->IsInPrimaryMainFrame() ||
        !navigation_handle->HasCommitted()) {
      return;
    }
    host_->NotifyTabUpdated(
        web_contents(),
        navigation_handle->IsSameDocument() ? std::string() : "loading",
        navigation_handle->GetURL().spec(), std::nullopt);
  }

  void DidStopLoading() override {
    host_->NotifyTabUpdated(web_contents(), "complete", std::nullopt,
                            std::nullopt);
  }

  void TitleWasSet(content::NavigationEntry* entry) override {
    host_->NotifyTabUpdated(web_contents(), "", std::nullopt,
                            base::UTF16ToUTF8(web_contents()->GetTitle()));
  }

  void WebContentsDestroyed() override {
    int tab_id = cached_tab_id_;
    if (tab_id < 0) {
      if (auto* api_wc = electron::api::WebContents::From(web_contents())) {
        tab_id = api_wc->ID();
      }
    }
    host_->HandleTabDestroyed(web_contents(), tab_id, meta_.window_id);
  }

 private:
  raw_ptr<ElectronExtensionBrowserHost> host_;
  ExtensionTabMeta meta_;
  int cached_tab_id_ = -1;
};

ElectronExtensionBrowserHost::ElectronExtensionBrowserHost(
    content::BrowserContext* browser_context)
    : browser_context_(browser_context) {
  if (auto* registry = ExtensionRegistry::Get(browser_context_))
    registry_observation_.Observe(registry);
}

ElectronExtensionBrowserHost::~ElectronExtensionBrowserHost() = default;

// static
ElectronExtensionBrowserHost* ElectronExtensionBrowserHost::Get(
    content::BrowserContext* browser_context) {
  return ElectronExtensionBrowserHostFactory::GetForBrowserContext(
      browser_context, /*create_if_missing=*/true);
}

// static
ElectronExtensionBrowserHost*
ElectronExtensionBrowserHost::FromBrowserContextIfExists(
    content::BrowserContext* browser_context) {
  return ElectronExtensionBrowserHostFactory::GetForBrowserContext(
      browser_context, /*create_if_missing=*/false);
}

void ElectronExtensionBrowserHost::Shutdown() {
  shutting_down_ = true;
  delegate_ = BrowserDelegate();
  tabs_.clear();
  icon_caches_.clear();
  registry_observation_.Reset();
  weak_factory_.InvalidateWeakPtrs();
  browser_context_ = nullptr;
}

void ElectronExtensionBrowserHost::OnExtensionLoaded(
    content::BrowserContext* browser_context,
    const Extension* extension) {
  if (shutting_down_ || !extension)
    return;
  LoadDefaultIconAsync(extension);
}

void ElectronExtensionBrowserHost::OnExtensionUnloaded(
    content::BrowserContext* browser_context,
    const Extension* extension,
    UnloadedExtensionReason reason) {
  if (extension)
    icon_caches_.erase(extension->id());
}

void ElectronExtensionBrowserHost::OnExtensionUninstalled(
    content::BrowserContext* browser_context,
    const Extension* extension,
    UninstallReason reason) {
  if (extension)
    icon_caches_.erase(extension->id());
}

void ElectronExtensionBrowserHost::SetBrowserDelegate(
    BrowserDelegate delegate) {
  if (shutting_down_)
    return;
  strict_tab_isolation_ = true;
  delegate_ = std::move(delegate);
}

void ElectronExtensionBrowserHost::ClearBrowserDelegate() {
  delegate_ = BrowserDelegate();
}

void ElectronExtensionBrowserHost::RegisterTab(content::WebContents* wc,
                                               const ExtensionTabMeta& meta) {
  if (shutting_down_ || !wc || wc->IsBeingDestroyed())
    return;

  strict_tab_isolation_ = true;

  if (meta.active) {
    for (auto& [other_wc, observer] : tabs_) {
      if (other_wc != wc) {
        ExtensionTabMeta updated = observer->meta();
        if (updated.window_id == meta.window_id && updated.active) {
          updated.active = false;
          observer->set_meta(updated);
        }
      }
    }
  }

  if (auto* api_wc = electron::api::WebContents::From(wc)) {
    // Attach ActiveTabPermissionGranter before TabObserver so cross-origin
    // revocations run prior to broadcasting tabs.onUpdated.
    EnsureActiveTabPermissionGranter(wc, api_wc->ID());
  }

  auto it = tabs_.find(wc);
  if (it != tabs_.end()) {
    bool became_active = !it->second->meta().active && meta.active;
    it->second->set_meta(meta);
    if (became_active) {
      if (auto* api_wc = electron::api::WebContents::From(wc)) {
        if (auto* router = EventRouter::Get(browser_context_)) {
          base::DictValue info;
          info.Set("tabId", api_wc->ID());
          info.Set("windowId", meta.window_id);
          base::ListValue args;
          args.Append(std::move(info));
          router->BroadcastEvent(std::make_unique<Event>(
              extensions::events::TABS_ON_ACTIVATED, "tabs.onActivated",
              std::move(args), browser_context_));
        }
      }
    }
    return;
  }

  tabs_.emplace(wc, std::make_unique<TabObserver>(this, wc, meta));
  if (auto* api_wc = electron::api::WebContents::From(wc)) {
    if (auto* router = EventRouter::Get(browser_context_)) {
      base::DictValue sanitized_tab = BuildTabDict(wc, nullptr);
      const int tab_id = api_wc->ID();
      const GURL committed_url = wc->GetLastCommittedURL();
      const std::string tab_title = base::UTF16ToUTF8(wc->GetTitle());

      base::ListValue initial_args;
      initial_args.Append(sanitized_tab.Clone());
      auto created_event = std::make_unique<Event>(
          extensions::events::TABS_ON_CREATED, "tabs.onCreated",
          std::move(initial_args), browser_context_);
      created_event->will_dispatch_callback = base::BindRepeating(
          [](const base::DictValue& base_tab, int tab_id, GURL committed_url,
             std::string tab_title, content::BrowserContext* /*context*/,
             mojom::ContextType /*target_context*/, const Extension* extension,
             const base::DictValue* /*filter*/,
             std::optional<base::ListValue>& event_args_out,
             mojom::EventFilteringInfoPtr& /*filtering_info_out*/,
             bool* dispatch_separate_event_out) -> bool {
            *dispatch_separate_event_out = false;
            base::DictValue copy = base_tab.Clone();
            if (CanExposeTabUrls(extension, tab_id, committed_url)) {
              copy.Set("url", committed_url.spec());
              copy.Set("title", tab_title);
            }
            base::ListValue args;
            args.Append(std::move(copy));
            event_args_out = std::move(args);
            return true;
          },
          base::OwnedRef(std::move(sanitized_tab)), tab_id, committed_url,
          tab_title);
      router->BroadcastEvent(std::move(created_event));

      if (meta.active) {
        base::DictValue info;
        info.Set("tabId", tab_id);
        info.Set("windowId", meta.window_id);
        base::ListValue active_args;
        active_args.Append(std::move(info));
        router->BroadcastEvent(std::make_unique<Event>(
            extensions::events::TABS_ON_ACTIVATED, "tabs.onActivated",
            std::move(active_args), browser_context_));
      }
    }
  }
}

void ElectronExtensionBrowserHost::UnregisterTab(content::WebContents* wc) {
  auto it = tabs_.find(wc);
  if (it == tabs_.end())
    return;
  int window_id = it->second->meta().window_id;
  int tab_id = -1;
  if (auto* api_wc = electron::api::WebContents::From(wc)) {
    tab_id = api_wc->ID();
  }
  tabs_.erase(it);
  if (auto* granter = ActiveTabPermissionGranter::FromWebContents(wc)) {
    if (auto* registry = shutting_down_
                             ? nullptr
                             : ExtensionRegistry::Get(browser_context_)) {
      for (const auto& extension : registry->GenerateInstalledExtensionsSet()) {
        granter->ClearActiveExtensionAndNotify(extension->id());
      }
    }
  }
  if (tab_id >= 0) {
    ClearTabState(tab_id);
    if (auto* router =
            shutting_down_ ? nullptr : EventRouter::Get(browser_context_)) {
      base::DictValue remove_info;
      remove_info.Set("windowId", window_id);
      remove_info.Set("isWindowClosing", false);
      base::ListValue args;
      args.Append(tab_id);
      args.Append(std::move(remove_info));
      router->BroadcastEvent(std::make_unique<Event>(
          extensions::events::TABS_ON_REMOVED, "tabs.onRemoved",
          std::move(args), browser_context_));
    }
  }
}

void ElectronExtensionBrowserHost::HandleTabDestroyed(content::WebContents* wc,
                                                      int tab_id,
                                                      int window_id) {
  tabs_.erase(wc);
  if (tab_id >= 0) {
    ClearTabState(tab_id);
    if (auto* router =
            shutting_down_ ? nullptr : EventRouter::Get(browser_context_)) {
      base::DictValue remove_info;
      remove_info.Set("windowId", window_id);
      remove_info.Set("isWindowClosing", false);
      base::ListValue args;
      args.Append(tab_id);
      args.Append(std::move(remove_info));
      router->BroadcastEvent(std::make_unique<Event>(
          extensions::events::TABS_ON_REMOVED, "tabs.onRemoved",
          std::move(args), browser_context_));
    }
  }
}

bool ElectronExtensionBrowserHost::HasRegisteredTabs() const {
  return !tabs_.empty();
}

bool ElectronExtensionBrowserHost::IsTabIsolationEnabled() const {
  return strict_tab_isolation_ || !tabs_.empty();
}

bool ElectronExtensionBrowserHost::IsTabRegistered(
    content::WebContents* wc) const {
  return tabs_.find(wc) != tabs_.end();
}

std::optional<ExtensionTabMeta> ElectronExtensionBrowserHost::GetTabMeta(
    content::WebContents* wc) const {
  auto it = tabs_.find(wc);
  if (it == tabs_.end())
    return std::nullopt;
  return it->second->meta();
}

content::WebContents* ElectronExtensionBrowserHost::GetActiveTab() const {
  content::WebContents* fallback = nullptr;
  for (content::WebContents* wc : GetRegisteredTabs()) {
    if (!fallback)
      fallback = wc;
    auto meta = GetTabMeta(wc);
    if (meta && meta->active)
      return wc;
  }
  return fallback;
}

std::vector<content::WebContents*>
ElectronExtensionBrowserHost::GetRegisteredTabs() const {
  struct Entry {
    int window_id;
    int index;
    int tab_id;
    raw_ptr<content::WebContents> wc = nullptr;
  };
  std::vector<Entry> sorted;
  sorted.reserve(tabs_.size());
  for (const auto& [wc, observer] : tabs_) {
    if (!wc || wc->IsBeingDestroyed())
      continue;
    auto* api_wc = electron::api::WebContents::From(wc);
    int tab_id = api_wc ? api_wc->ID() : 0;
    const ExtensionTabMeta meta = observer->meta();
    sorted.push_back({meta.window_id, meta.index, tab_id, wc});
  }
  std::sort(sorted.begin(), sorted.end(), [](const Entry& a, const Entry& b) {
    return std::tie(a.window_id, a.index, a.tab_id) <
           std::tie(b.window_id, b.index, b.tab_id);
  });

  std::vector<content::WebContents*> result;
  result.reserve(sorted.size());
  for (const auto& entry : sorted)
    result.push_back(entry.wc);
  return result;
}

void ElectronExtensionBrowserHost::NotifyTabUpdated(
    content::WebContents* wc,
    const std::string& status,
    const std::optional<std::string>& url,
    const std::optional<std::string>& title) {
  if (shutting_down_ || !wc)
    return;
  auto* api_wc = electron::api::WebContents::From(wc);
  auto* router = EventRouter::Get(browser_context_);
  if (!api_wc || !router)
    return;

  const int tab_id = api_wc->ID();
  const GURL committed_url = wc->GetLastCommittedURL();
  const std::string full_title = base::UTF16ToUTF8(wc->GetTitle());

  base::DictValue sanitized_change;
  if (!status.empty())
    sanitized_change.Set("status", status);
  base::DictValue sanitized_tab = BuildTabDict(wc, nullptr);

  if (sanitized_change.empty() && !url && !title)
    return;

  base::ListValue initial_args;
  initial_args.Append(tab_id);
  initial_args.Append(sanitized_change.Clone());
  initial_args.Append(sanitized_tab.Clone());

  auto event = std::make_unique<Event>(
      extensions::events::TABS_ON_UPDATED, "tabs.onUpdated",
      std::move(initial_args), browser_context_);
  event->will_dispatch_callback = base::BindRepeating(
      [](int tab_id, std::string status, std::optional<std::string> changed_url,
         std::optional<std::string> changed_title, GURL committed_url,
         std::string full_title, const base::DictValue& base_tab,
         content::BrowserContext* /*context*/,
         mojom::ContextType /*target_context*/, const Extension* extension,
         const base::DictValue* /*filter*/,
         std::optional<base::ListValue>& event_args_out,
         mojom::EventFilteringInfoPtr& /*filtering_info_out*/,
         bool* dispatch_separate_event_out) -> bool {
        *dispatch_separate_event_out = false;
        const bool can_expose =
            CanExposeTabUrls(extension, tab_id, committed_url);
        base::DictValue change_info;
        if (!status.empty())
          change_info.Set("status", status);
        if (can_expose) {
          if (changed_url)
            change_info.Set("url", *changed_url);
          if (changed_title)
            change_info.Set("title", *changed_title);
        }
        if (change_info.empty())
          return false;

        base::DictValue tab_copy = base_tab.Clone();
        if (can_expose) {
          tab_copy.Set("url", committed_url.spec());
          tab_copy.Set("title", full_title);
        }
        base::ListValue args;
        args.Append(tab_id);
        args.Append(std::move(change_info));
        args.Append(std::move(tab_copy));
        event_args_out = std::move(args);
        return true;
      },
      tab_id, status, url, title, committed_url, full_title,
      base::OwnedRef(std::move(sanitized_tab)));
  router->BroadcastEvent(std::move(event));
}

ExtensionActionState ElectronExtensionBrowserHost::GetActionState(
    const Extension* extension,
    int tab_id) {
  ExtensionActionState state;
  if (shutting_down_ || !extension || !browser_context_)
    return state;

  state.title = extension->name();
  if (const auto* info = ActionInfo::GetExtensionActionInfo(extension)) {
    if (!info->default_title.empty())
      state.title = info->default_title;
    if (info->default_popup_url.is_valid())
      state.popup_url = info->default_popup_url.spec();
    state.enabled = info->default_state != ActionInfo::DefaultState::kDisabled;
  }

  const int query_tab_id =
      tab_id >= 0 ? tab_id : ExtensionAction::kDefaultTabId;
  if (auto* action_manager = ExtensionActionManager::Get(browser_context_)) {
    if (ExtensionAction* action =
            action_manager->GetExtensionAction(*extension)) {
      if (action->HasTitle(query_tab_id) ||
          action->HasTitle(ExtensionAction::kDefaultTabId)) {
        state.title = action->GetTitle(query_tab_id);
      }
      state.badge_text = action->GetExplicitlySetBadgeText(query_tab_id);
      if (action->HasBadgeBackgroundColor(query_tab_id) ||
          action->HasBadgeBackgroundColor(ExtensionAction::kDefaultTabId)) {
        state.badge_bg_color =
            SkColorToCssRgba(action->GetBadgeBackgroundColor(query_tab_id));
      }
      if (action->HasBadgeTextColor(query_tab_id) ||
          action->HasBadgeTextColor(ExtensionAction::kDefaultTabId)) {
        state.badge_text_color =
            SkColorToCssRgba(action->GetBadgeTextColor(query_tab_id));
      }
      state.enabled = action->GetIsVisible(query_tab_id);
      GURL popup = action->GetPopupUrl(query_tab_id);
      state.popup_url = popup.is_valid() ? popup.spec() : std::string();
    }
  }

  auto* registry = ExtensionRegistry::Get(browser_context_);
  const bool is_enabled =
      registry && registry->enabled_extensions().Contains(extension->id());
  if (auto it = icon_caches_.find(extension->id()); it != icon_caches_.end()) {
    const auto& cache = it->second;
    if (tab_id >= 0) {
      if (auto tab_it = cache.per_tab_icon_data_urls.find(tab_id);
          tab_it != cache.per_tab_icon_data_urls.end()) {
        state.icon_data_url = tab_it->second;
        return state;
      }
    }
    if (!cache.default_icon_data_url.empty()) {
      state.icon_data_url = cache.default_icon_data_url;
    } else if (is_enabled && !cache.default_icon_requested) {
      LoadDefaultIconAsync(extension);
    }
  } else if (is_enabled) {
    LoadDefaultIconAsync(extension);
  }
  return state;
}

void ElectronExtensionBrowserHost::SetActionTitle(const Extension* extension,
                                                  int tab_id,
                                                  const std::string& title) {
  if (shutting_down_ || !extension || !browser_context_)
    return;
  auto* action_manager = ExtensionActionManager::Get(browser_context_);
  ExtensionAction* action =
      action_manager ? action_manager->GetExtensionAction(*extension) : nullptr;
  if (!action)
    return;
  std::string bounded(
      base::TruncateUTF8ToByteSize(title, kMaxActionTitleBytes));
  action->SetTitle(tab_id >= 0 ? tab_id : ExtensionAction::kDefaultTabId,
                   bounded);
  NotifyActionUpdated(extension, tab_id);
}

void ElectronExtensionBrowserHost::SetActionPopup(
    const Extension* extension,
    int tab_id,
    const std::string& popup_url) {
  if (shutting_down_ || !extension || !browser_context_)
    return;
  auto* action_manager = ExtensionActionManager::Get(browser_context_);
  ExtensionAction* action =
      action_manager ? action_manager->GetExtensionAction(*extension) : nullptr;
  if (!action)
    return;
  GURL url(popup_url);
  if (!popup_url.empty() &&
      (!url.is_valid() || !extension->origin().IsSameOriginWith(url))) {
    return;
  }
  action->SetPopupUrl(tab_id >= 0 ? tab_id : ExtensionAction::kDefaultTabId,
                      url);
  NotifyActionUpdated(extension, tab_id);
}

void ElectronExtensionBrowserHost::SetActionBadgeText(
    const Extension* extension,
    int tab_id,
    const std::optional<std::string>& text) {
  if (shutting_down_ || !extension || !browser_context_)
    return;
  auto* action_manager = ExtensionActionManager::Get(browser_context_);
  ExtensionAction* action =
      action_manager ? action_manager->GetExtensionAction(*extension) : nullptr;
  if (!action)
    return;
  const int target_tab = tab_id >= 0 ? tab_id : ExtensionAction::kDefaultTabId;
  if (!text) {
    if (tab_id >= 0)
      action->ClearBadgeText(tab_id);
    else
      action->SetBadgeText(ExtensionAction::kDefaultTabId, std::string());
  } else {
    action->SetBadgeText(target_tab, std::string(base::TruncateUTF8ToByteSize(
                                         *text, kMaxBadgeTextBytes)));
  }
  NotifyActionUpdated(extension, tab_id);
}

void ElectronExtensionBrowserHost::SetActionBadgeBackgroundColor(
    const Extension* extension,
    int tab_id,
    SkColor color) {
  if (shutting_down_ || !extension || !browser_context_)
    return;
  auto* action_manager = ExtensionActionManager::Get(browser_context_);
  ExtensionAction* action =
      action_manager ? action_manager->GetExtensionAction(*extension) : nullptr;
  if (!action)
    return;
  action->SetBadgeBackgroundColor(
      tab_id >= 0 ? tab_id : ExtensionAction::kDefaultTabId, color);
  NotifyActionUpdated(extension, tab_id);
}

void ElectronExtensionBrowserHost::SetActionBadgeTextColor(
    const Extension* extension,
    int tab_id,
    SkColor color) {
  if (shutting_down_ || !extension || !browser_context_)
    return;
  auto* action_manager = ExtensionActionManager::Get(browser_context_);
  ExtensionAction* action =
      action_manager ? action_manager->GetExtensionAction(*extension) : nullptr;
  if (!action)
    return;
  action->SetBadgeTextColor(
      tab_id >= 0 ? tab_id : ExtensionAction::kDefaultTabId, color);
  NotifyActionUpdated(extension, tab_id);
}

void ElectronExtensionBrowserHost::SetActionEnabled(const Extension* extension,
                                                    int tab_id,
                                                    bool enabled) {
  if (shutting_down_ || !extension || !browser_context_)
    return;
  auto* action_manager = ExtensionActionManager::Get(browser_context_);
  ExtensionAction* action =
      action_manager ? action_manager->GetExtensionAction(*extension) : nullptr;
  if (!action)
    return;
  action->SetIsVisible(tab_id >= 0 ? tab_id : ExtensionAction::kDefaultTabId,
                       enabled);
  NotifyActionUpdated(extension, tab_id);
}

void ElectronExtensionBrowserHost::SetActionIcon(const Extension* extension,
                                                 int tab_id,
                                                 const gfx::Image& image) {
  if (shutting_down_ || !extension || !browser_context_ || image.IsEmpty())
    return;
  auto* action_manager = ExtensionActionManager::Get(browser_context_);
  ExtensionAction* action =
      action_manager ? action_manager->GetExtensionAction(*extension) : nullptr;
  if (!action)
    return;
  std::string data_url = EncodeImageToPngDataUrl(image);
  if (data_url.empty())
    return;
  const int target_tab = tab_id >= 0 ? tab_id : ExtensionAction::kDefaultTabId;
  action->SetIcon(target_tab, image);
  auto& cache = icon_caches_[extension->id()];
  if (tab_id >= 0) {
    cache.per_tab_icon_data_urls[tab_id] = std::move(data_url);
  } else {
    cache.default_icon_requested = true;
    cache.default_icon_explicitly_set = true;
    cache.default_icon_data_url = std::move(data_url);
  }
  NotifyActionUpdated(extension, tab_id);
}

void ElectronExtensionBrowserHost::ClearTabState(int tab_id) {
  if (tab_id < 0 || !browser_context_)
    return;
  if (auto* action_manager = ExtensionActionManager::Get(browser_context_)) {
    if (auto* registry = ExtensionRegistry::Get(browser_context_)) {
      for (const auto& extension : registry->GenerateInstalledExtensionsSet()) {
        if (ExtensionAction* action =
                action_manager->GetExtensionAction(*extension)) {
          action->ClearAllValuesForTab(tab_id);
        }
      }
    }
  }
  for (auto& [_, cache] : icon_caches_)
    cache.per_tab_icon_data_urls.erase(tab_id);
}

void ElectronExtensionBrowserHost::ClearExtensionState(
    const std::string& extension_id) {
  icon_caches_.erase(extension_id);
}

std::optional<std::string> ElectronExtensionBrowserHost::TriggerAction(
    const Extension* extension,
    int tab_id) {
  if (shutting_down_ || !extension || !browser_context_)
    return std::nullopt;
  auto* registry = ExtensionRegistry::Get(browser_context_);
  if (!registry || !registry->enabled_extensions().Contains(extension->id()))
    return std::nullopt;

  content::WebContents* target_wc = nullptr;
  int resolved_tab_id = -1;
  if (tab_id >= 0) {
    auto* api_wc = GetElectronTabById(tab_id, browser_context_);
    if (!api_wc || !api_wc->web_contents())
      return std::nullopt;
    target_wc = api_wc->web_contents();
    resolved_tab_id = api_wc->ID();
  } else {
    target_wc = GetActiveTab();
    if (target_wc) {
      if (auto* api_wc = electron::api::WebContents::From(target_wc))
        resolved_tab_id = api_wc->ID();
    }
  }

  ExtensionActionState state = GetActionState(extension, resolved_tab_id);
  if (!state.enabled)
    return std::nullopt;

  if (target_wc) {
    if (auto* granter =
            EnsureActiveTabPermissionGranter(target_wc, resolved_tab_id)) {
      granter->GrantIfRequested(extension);
    }
  }

  if (!state.popup_url.empty())
    return state.popup_url;

  base::ListValue args;
  if (target_wc) {
    args.Append(BuildTabDict(target_wc, extension));
  } else {
    base::DictValue fallback;
    fallback.Set("id", resolved_tab_id >= 0 ? resolved_tab_id : 0);
    fallback.Set("index", 0);
    fallback.Set("groupId", -1);
    fallback.Set("splitViewId", -1);
    fallback.Set("windowId", 1);
    fallback.Set("selected", true);
    fallback.Set("lastAccessed", 0.0);
    fallback.Set("highlighted", true);
    fallback.Set("active", true);
    fallback.Set("pinned", false);
    fallback.Set("frozen", false);
    fallback.Set("discarded", false);
    fallback.Set("autoDiscardable", true);
    fallback.Set("incognito", browser_context_->IsOffTheRecord());
    args.Append(std::move(fallback));
  }

  const auto* info = ActionInfo::GetExtensionActionInfo(extension);
  int histogram = extensions::events::ACTION_ON_CLICKED;
  std::string event_name = "action.onClicked";
  if (info && info->type == ActionInfo::Type::kBrowser) {
    histogram = extensions::events::BROWSER_ACTION_ON_CLICKED;
    event_name = "browserAction.onClicked";
  } else if (info && info->type == ActionInfo::Type::kPage) {
    histogram = extensions::events::PAGE_ACTION_ON_CLICKED;
    event_name = "pageAction.onClicked";
  }

  if (auto* router = EventRouter::Get(browser_context_)) {
    auto event =
        std::make_unique<Event>(static_cast<events::HistogramValue>(histogram),
                                event_name, std::move(args), browser_context_);
    router->DispatchEventToExtension(extension->id(), std::move(event));
  }
  return std::nullopt;
}

void ElectronExtensionBrowserHost::LoadDefaultIconAsync(
    const Extension* extension) {
  if (shutting_down_ || !extension || !browser_context_)
    return;
  auto* registry = ExtensionRegistry::Get(browser_context_);
  if (!registry || !registry->enabled_extensions().Contains(extension->id()))
    return;
  auto& cache = icon_caches_[extension->id()];
  if (cache.default_icon_requested)
    return;
  cache.default_icon_requested = true;
  const uint64_t generation = ++next_icon_load_generation_;
  cache.default_icon_generation = generation;

  std::string rel_path;
  if (const auto* info = ActionInfo::GetExtensionActionInfo(extension);
      info && !info->default_icon.empty()) {
    rel_path = info->default_icon.Get(32, ExtensionIconSet::Match::kBigger);
    if (rel_path.empty())
      rel_path = info->default_icon.Get(32, ExtensionIconSet::Match::kSmaller);
  }
  if (rel_path.empty()) {
    const auto& icons = IconsInfo::GetIcons(extension);
    if (!icons.empty()) {
      rel_path = icons.Get(32, ExtensionIconSet::Match::kBigger);
      if (rel_path.empty())
        rel_path = icons.Get(32, ExtensionIconSet::Match::kSmaller);
    }
  }
  if (rel_path.empty())
    return;

  ExtensionResource resource = extension->GetResource(rel_path);
  if (resource.empty())
    return;

  if (auto* loader = ImageLoader::Get(browser_context_)) {
    loader->LoadImageAsync(
        extension, resource, gfx::Size(64, 64),
        base::BindOnce(&ElectronExtensionBrowserHost::OnDefaultIconLoaded,
                       weak_factory_.GetWeakPtr(), extension->id(),
                       generation));
  }
}

void ElectronExtensionBrowserHost::OnDefaultIconLoaded(
    const std::string& extension_id,
    uint64_t generation,
    const gfx::Image& image) {
  if (shutting_down_ || image.IsEmpty() || !browser_context_)
    return;
  auto* registry = ExtensionRegistry::Get(browser_context_);
  const Extension* extension =
      registry ? registry->enabled_extensions().GetByID(extension_id) : nullptr;
  if (!extension) {
    if (auto it = icon_caches_.find(extension_id); it != icon_caches_.end()) {
      if (it->second.default_icon_explicitly_set) {
        it->second.default_icon_requested = false;
      } else {
        icon_caches_.erase(it);
      }
    }
    return;
  }
  auto it = icon_caches_.find(extension_id);
  if (it == icon_caches_.end() ||
      it->second.default_icon_generation != generation ||
      it->second.default_icon_explicitly_set) {
    return;
  }
  std::string data_url = EncodeImageToPngDataUrl(image);
  if (data_url.empty())
    return;
  it->second.default_icon_data_url = std::move(data_url);
  NotifyActionUpdated(extension, -1);
}

void ElectronExtensionBrowserHost::NotifyActionUpdated(
    const Extension* extension,
    int tab_id) {
  auto cb = delegate_.on_action_updated;
  if (shutting_down_ || !cb || !extension)
    return;
  std::optional<int> opt_tab =
      tab_id >= 0 ? std::optional<int>(tab_id) : std::nullopt;
  cb.Run(extension->id(), opt_tab, GetActionState(extension, tab_id));
}

base::DictValue ElectronExtensionBrowserHost::BuildTabDict(
    content::WebContents* wc,
    const Extension* extension) const {
  base::DictValue dict;
  if (!wc)
    return dict;
  auto* api_wc = electron::api::WebContents::From(wc);
  int tab_id = api_wc ? api_wc->ID() : -1;
  auto meta = GetTabMeta(wc);
  const bool active = meta ? meta->active : (api_wc && api_wc->IsFocused());
  dict.Set("id", tab_id);
  dict.Set("index", meta ? meta->index : 0);
  dict.Set("groupId", -1);
  dict.Set("splitViewId", -1);
  dict.Set("windowId", meta ? meta->window_id : 1);
  dict.Set("selected", active);
  dict.Set("lastAccessed", 0.0);
  dict.Set("active", active);
  dict.Set("highlighted", active);
  dict.Set("pinned", false);
  dict.Set("audible", wc->IsCurrentlyAudible());
  dict.Set("frozen", false);
  dict.Set("discarded", false);
  dict.Set("autoDiscardable", true);
  dict.Set("incognito", browser_context_->IsOffTheRecord());
  const GURL& url = wc->GetLastCommittedURL();
  if (CanExposeTabUrls(extension, tab_id, url)) {
    dict.Set("url", url.spec());
    dict.Set("title", base::UTF16ToUTF8(wc->GetTitle()));
  }
  return dict;
}

//
// ElectronExtensionBrowserHostFactory
//

// static
ElectronExtensionBrowserHost*
ElectronExtensionBrowserHostFactory::GetForBrowserContext(
    content::BrowserContext* browser_context,
    bool create_if_missing) {
  if (!browser_context)
    return nullptr;
  return static_cast<ElectronExtensionBrowserHost*>(
      GetInstance()->GetServiceForBrowserContext(browser_context,
                                                 create_if_missing));
}

// static
ElectronExtensionBrowserHostFactory*
ElectronExtensionBrowserHostFactory::GetInstance() {
  static base::NoDestructor<ElectronExtensionBrowserHostFactory> instance;
  return instance.get();
}

ElectronExtensionBrowserHostFactory::ElectronExtensionBrowserHostFactory()
    : BrowserContextKeyedServiceFactory(
          "ElectronExtensionBrowserHost",
          BrowserContextDependencyManager::GetInstance()) {
  DependsOn(ExtensionRegistryFactory::GetInstance());
  DependsOn(EventRouterFactory::GetInstance());
  DependsOn(ExtensionActionManager::GetFactory());
  DependsOn(ImageLoaderFactory::GetInstance());
}

ElectronExtensionBrowserHostFactory::~ElectronExtensionBrowserHostFactory() =
    default;

std::unique_ptr<KeyedService>
ElectronExtensionBrowserHostFactory::BuildServiceInstanceForBrowserContext(
    content::BrowserContext* browser_context) const {
  return std::make_unique<ElectronExtensionBrowserHost>(browser_context);
}

content::BrowserContext*
ElectronExtensionBrowserHostFactory::GetBrowserContextToUse(
    content::BrowserContext* browser_context) const {
  return browser_context;
}

}  // namespace extensions
