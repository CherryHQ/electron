// Copyright (c) 2026 Anthropic PBC
// Use of this source code is governed by the MIT license that can be
// found in the LICENSE file.

#ifndef ELECTRON_SHELL_BROWSER_EXTENSIONS_ELECTRON_EXTENSION_TAB_UTIL_H_
#define ELECTRON_SHELL_BROWSER_EXTENSIONS_ELECTRON_EXTENSION_TAB_UTIL_H_

#include <optional>

namespace content {
class BrowserContext;
}  // namespace content

namespace electron::api {
class WebContents;
}  // namespace electron::api

namespace extensions {

// Resolves a concrete non-negative |tab_id| to an electron::api::WebContents
// within |browser_context| and the registered tab boundary (never resolves
// TAB_ID_NONE = -1, preserving ExtensionsBrowserClient::IsValidTabId semantics).
electron::api::WebContents* GetElectronTabById(
    int tab_id,
    content::BrowserContext* browser_context);

// Resolves |tab_id| when specified, or falls back to the active tab in
// |browser_context| (still strictly bounded by tab isolation when enabled).
electron::api::WebContents* GetElectronTabOrActive(
    std::optional<int> tab_id,
    content::BrowserContext* browser_context);

}  // namespace extensions

#endif  // ELECTRON_SHELL_BROWSER_EXTENSIONS_ELECTRON_EXTENSION_TAB_UTIL_H_
