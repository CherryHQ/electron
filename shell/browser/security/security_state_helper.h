// Copyright (c) 2026 Cherry Studio.
// Use of this source code is governed by the MIT license that can be
// found in the LICENSE file.

#ifndef ELECTRON_SHELL_BROWSER_SECURITY_SECURITY_STATE_HELPER_H_
#define ELECTRON_SHELL_BROWSER_SECURITY_SECURITY_STATE_HELPER_H_

#include <optional>
#include <string>

#include "components/security_state/core/security_state.h"
#include "content/public/browser/web_contents_user_data.h"
#include "shell/common/gin_converters/browser_apis_converter.h"
#include "url/gurl.h"

namespace content {
class WebContents;
}

namespace electron::browser_apis {

// Stores a NavigationSafetyHandler threat override for a WebContents URL so
// getSecurityState() and security-state-changed report 'dangerous' even when
// TLS itself is valid (e.g. phishing/malware flagged on HTTPS).
class WebContentsSecurityOverride
    : public content::WebContentsUserData<WebContentsSecurityOverride> {
 public:
  ~WebContentsSecurityOverride() override;

  static void SetThreatForUrl(
      content::WebContents* web_contents,
      const GURL& url,
      security_state::MaliciousContentStatus status);
  static void Clear(content::WebContents* web_contents);

  const GURL& url() const { return url_; }
  security_state::MaliciousContentStatus status() const { return status_; }

 private:
  friend class content::WebContentsUserData<WebContentsSecurityOverride>;
  explicit WebContentsSecurityOverride(content::WebContents* web_contents);

  GURL url_;
  security_state::MaliciousContentStatus status_ =
      security_state::MALICIOUS_CONTENT_STATUS_NONE;

  WEB_CONTENTS_USER_DATA_KEY_DECL();
};

security_state::MaliciousContentStatus ParseThreatType(
    const std::optional<std::string>& threat_type);

SecurityStateInfo BuildSecurityState(content::WebContents* web_contents);

}  // namespace electron::browser_apis

#endif  // ELECTRON_SHELL_BROWSER_SECURITY_SECURITY_STATE_HELPER_H_
