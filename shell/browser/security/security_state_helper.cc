// Copyright (c) 2026 Cherry Studio.
// Use of this source code is governed by the MIT license that can be
// found in the LICENSE file.

#include "shell/browser/security/security_state_helper.h"

#include "components/security_state/content/content_utils.h"
#include "content/public/browser/navigation_handle.h"
#include "content/public/browser/page.h"
#include "content/public/browser/render_frame_host.h"
#include "content/public/browser/web_contents.h"
#include "net/cert/cert_status_flags.h"
#include "net/cert/x509_certificate.h"

namespace electron::browser_apis {

PAGE_USER_DATA_KEY_IMPL(PageSecurityOverride);

PageSecurityOverride::PageSecurityOverride(
    content::Page& page,
    security_state::MaliciousContentStatus status)
    : content::PageUserData<PageSecurityOverride>(page), status_(status) {}

PageSecurityOverride::~PageSecurityOverride() = default;

WEB_CONTENTS_USER_DATA_KEY_IMPL(WebContentsSecurityOverride);

WebContentsSecurityOverride::WebContentsSecurityOverride(
    content::WebContents* web_contents)
    : content::WebContentsUserData<WebContentsSecurityOverride>(*web_contents),
      content::WebContentsObserver(web_contents) {}

WebContentsSecurityOverride::~WebContentsSecurityOverride() = default;

// static
void WebContentsSecurityOverride::SetPendingThreatForNavigation(
    content::WebContents* web_contents,
    int64_t navigation_id,
    security_state::MaliciousContentStatus status) {
  if (!web_contents)
    return;
  if (status == security_state::MALICIOUS_CONTENT_STATUS_NONE) {
    ClearPendingThreatForNavigation(web_contents, navigation_id);
    return;
  }
  CreateForWebContents(web_contents);
  if (auto* data = FromWebContents(web_contents)) {
    if (data->pending_threats_.size() >= 64)
      data->pending_threats_.clear();
    data->pending_threats_[navigation_id] = status;
  }
}

// static
void WebContentsSecurityOverride::ClearPendingThreatForNavigation(
    content::WebContents* web_contents,
    int64_t navigation_id) {
  if (!web_contents)
    return;
  if (auto* data = FromWebContents(web_contents))
    data->pending_threats_.erase(navigation_id);
}

// static
void WebContentsSecurityOverride::Clear(content::WebContents* web_contents) {
  if (!web_contents)
    return;
  if (auto* data = FromWebContents(web_contents))
    data->pending_threats_.clear();
  PageSecurityOverride::DeleteForPage(web_contents->GetPrimaryPage());
  web_contents->DidChangeVisibleSecurityState();
}

void WebContentsSecurityOverride::DidFinishNavigation(
    content::NavigationHandle* navigation_handle) {
  if (!navigation_handle || !navigation_handle->IsInPrimaryMainFrame())
    return;

  std::optional<security_state::MaliciousContentStatus> pending_status;
  if (auto it = pending_threats_.find(navigation_handle->GetNavigationId());
      it != pending_threats_.end()) {
    pending_status = it->second;
    pending_threats_.erase(it);
  }

  if (navigation_handle->HasCommitted() &&
      !navigation_handle->IsSameDocument()) {
    if (pending_status &&
        *pending_status != security_state::MALICIOUS_CONTENT_STATUS_NONE) {
      if (auto* rfh = navigation_handle->GetRenderFrameHost()) {
        PageSecurityOverride::CreateForPage(rfh->GetPage(), *pending_status);
      }
    }
    web_contents()->DidChangeVisibleSecurityState();
  }
}

security_state::MaliciousContentStatus ParseThreatType(
    const std::optional<std::string>& threat_type) {
  if (!threat_type)
    return security_state::MALICIOUS_CONTENT_STATUS_NONE;
  if (*threat_type == "malware")
    return security_state::MALICIOUS_CONTENT_STATUS_MALWARE;
  if (*threat_type == "phishing")
    return security_state::MALICIOUS_CONTENT_STATUS_SOCIAL_ENGINEERING;
  if (*threat_type == "unwanted")
    return security_state::MALICIOUS_CONTENT_STATUS_UNWANTED_SOFTWARE;
  if (*threat_type == "billing")
    return security_state::MALICIOUS_CONTENT_STATUS_BILLING;
  return security_state::MALICIOUS_CONTENT_STATUS_NONE;
}

SecurityStateInfo BuildSecurityState(content::WebContents* web_contents) {
  SecurityStateInfo info;
  if (!web_contents)
    return info;

  std::unique_ptr<security_state::VisibleSecurityState> visible_state =
      security_state::GetVisibleSecurityState(web_contents);
  if (!visible_state)
    return info;

  if (auto* page_override =
          PageSecurityOverride::GetForPage(web_contents->GetPrimaryPage())) {
    visible_state->malicious_content_status = page_override->status();
  }

  info.level = security_state::GetSecurityLevel(*visible_state);
  info.scheme_is_cryptographic = visible_state->is_error_page
                                     ? false
                                     : visible_state->url.SchemeIsCryptographic();
  info.displayed_mixed_content = visible_state->displayed_mixed_content;
  info.ran_mixed_content = visible_state->ran_mixed_content;
  info.malicious_content_status = visible_state->malicious_content_status;
  info.certificate = visible_state->certificate;

  const net::CertStatus status = visible_state->cert_status;
  if (status & net::CERT_STATUS_COMMON_NAME_INVALID)
    info.cert_status.emplace_back("common-name-invalid");
  if (status & net::CERT_STATUS_DATE_INVALID)
    info.cert_status.emplace_back("date-invalid");
  if (status & net::CERT_STATUS_AUTHORITY_INVALID)
    info.cert_status.emplace_back("authority-invalid");
  if (status & net::CERT_STATUS_REVOKED)
    info.cert_status.emplace_back("revoked");
  if (status & net::CERT_STATUS_WEAK_SIGNATURE_ALGORITHM)
    info.cert_status.emplace_back("weak-signature");
  if (status & net::CERT_STATUS_WEAK_KEY)
    info.cert_status.emplace_back("weak-key");
  if (status & net::CERT_STATUS_PINNED_KEY_MISSING)
    info.cert_status.emplace_back("pinned-key-missing");
  if (info.cert_status.empty() && net::IsCertStatusError(status))
    info.cert_status.emplace_back("unknown");

  return info;
}

}  // namespace electron::browser_apis
