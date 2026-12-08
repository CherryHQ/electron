// Copyright (c) 2026 Anthropic PBC
// Use of this source code is governed by the MIT license that can be
// found in the LICENSE file.

#include "shell/browser/extensions/electron_extension_tab_util.h"

#include "content/public/browser/web_contents.h"
#include "shell/browser/api/electron_api_web_contents.h"
#include "shell/browser/extensions/electron_extension_browser_host.h"

namespace extensions {

electron::api::WebContents* GetElectronTabById(
    int tab_id,
    content::BrowserContext* browser_context) {
  if (tab_id < 0 || !browser_context)
    return nullptr;

  auto* contents = electron::api::WebContents::FromID(tab_id);
  if (!contents || !contents->web_contents())
    return nullptr;
  if (contents->web_contents()->GetBrowserContext() != browser_context)
    return nullptr;

  auto* host =
      ElectronExtensionBrowserHost::FromBrowserContextIfExists(browser_context);
  if (host && host->IsTabIsolationEnabled() &&
      !host->IsTabRegistered(contents->web_contents())) {
    return nullptr;
  }
  return contents;
}

electron::api::WebContents* GetElectronTabOrActive(
    std::optional<int> tab_id,
    content::BrowserContext* browser_context) {
  if (!browser_context)
    return nullptr;
  if (tab_id && *tab_id >= 0)
    return GetElectronTabById(*tab_id, browser_context);
  if (tab_id && *tab_id != -1)
    return nullptr;

  auto* host =
      ElectronExtensionBrowserHost::FromBrowserContextIfExists(browser_context);
  if (host && host->IsTabIsolationEnabled()) {
    if (content::WebContents* active_wc = host->GetActiveTab())
      return electron::api::WebContents::From(active_wc);
    return nullptr;
  }

  for (auto* wc : electron::api::WebContents::GetWebContentsList()) {
    if (wc && wc->web_contents() &&
        wc->web_contents()->GetBrowserContext() == browser_context &&
        wc->IsFocused()) {
      return wc;
    }
  }
  return nullptr;
}

}  // namespace extensions
