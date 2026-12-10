// Copyright (c) 2026 Cherry Studio.
// Use of this source code is governed by the MIT license that can be
// found in the LICENSE file.

#ifndef ELECTRON_SHELL_BROWSER_SECURITY_SECURITY_STATE_HELPER_H_
#define ELECTRON_SHELL_BROWSER_SECURITY_SECURITY_STATE_HELPER_H_

#include <cstdint>
#include <optional>
#include <string>

#include "base/containers/flat_map.h"
#include "components/security_state/core/security_state.h"
#include "content/public/browser/page_user_data.h"
#include "content/public/browser/web_contents_observer.h"
#include "content/public/browser/web_contents_user_data.h"
#include "shell/common/gin_converters/browser_apis_converter.h"

namespace content {
class NavigationHandle;
class Page;
class WebContents;
}

namespace electron::browser_apis {

// Scoped to a committed primary content::Page so same-document hash/state
// mutations preserve threat state while cross-document navigations clear it.
class PageSecurityOverride : public content::PageUserData<PageSecurityOverride> {
 public:
  ~PageSecurityOverride() override;

  security_state::MaliciousContentStatus status() const { return status_; }

 private:
  friend class content::PageUserData<PageSecurityOverride>;
  PageSecurityOverride(content::Page& page,
                       security_state::MaliciousContentStatus status);

  security_state::MaliciousContentStatus status_;

  PAGE_USER_DATA_KEY_DECL();
};

// Tracks pending primary main-frame navigation threat overrides and commits
// them to the destination PageSecurityOverride on navigation commit.
class WebContentsSecurityOverride
    : public content::WebContentsUserData<WebContentsSecurityOverride>,
      public content::WebContentsObserver {
 public:
  ~WebContentsSecurityOverride() override;

  static void SetPendingThreatForNavigation(
      content::WebContents* web_contents,
      int64_t navigation_id,
      security_state::MaliciousContentStatus status);
  static void ClearPendingThreatForNavigation(
      content::WebContents* web_contents,
      int64_t navigation_id);
  static void Clear(content::WebContents* web_contents);

 private:
  friend class content::WebContentsUserData<WebContentsSecurityOverride>;
  explicit WebContentsSecurityOverride(content::WebContents* web_contents);

  // content::WebContentsObserver:
  void DidFinishNavigation(content::NavigationHandle* navigation_handle) override;

  base::flat_map<int64_t, security_state::MaliciousContentStatus>
      pending_threats_;

  WEB_CONTENTS_USER_DATA_KEY_DECL();
};

security_state::MaliciousContentStatus ParseThreatType(
    const std::optional<std::string>& threat_type);

SecurityStateInfo BuildSecurityState(content::WebContents* web_contents);

}  // namespace electron::browser_apis

#endif  // ELECTRON_SHELL_BROWSER_SECURITY_SECURITY_STATE_HELPER_H_
