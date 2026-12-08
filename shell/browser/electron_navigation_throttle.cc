// Copyright (c) 2015 GitHub, Inc.
// Use of this source code is governed by the MIT license that can be
// found in the LICENSE file.

#include "shell/browser/electron_navigation_throttle.h"

#include <optional>
#include <utility>
#include <vector>

#include "content/browser/renderer_host/render_frame_host_impl.h"  // nogncheck
#include "content/public/browser/navigation_handle.h"
#include "content/public/browser/web_contents.h"
#include "electron/buildflags/buildflags.h"
#include "shell/browser/api/electron_api_web_contents.h"
#include "shell/browser/async_decision_helper.h"
#include "shell/browser/electron_browser_context.h"
#include "shell/browser/javascript_environment.h"
#include "shell/browser/security/security_state_helper.h"
#include "ui/base/page_transition_types.h"

namespace electron {

ElectronNavigationThrottle::ElectronNavigationThrottle(
    content::NavigationThrottleRegistry& registry)
    : content::NavigationThrottle(registry) {}

ElectronNavigationThrottle::~ElectronNavigationThrottle() = default;

const char* ElectronNavigationThrottle::GetNameForLogging() {
  return "ElectronNavigationThrottle";
}

content::NavigationThrottle::ThrottleCheckResult
ElectronNavigationThrottle::WillStartRequest() {
  auto* handle = navigation_handle();
  auto* contents = handle->GetWebContents();
  if (!contents) {
    NOTREACHED();
  }

  v8::Isolate* isolate = JavascriptEnvironment::GetIsolate();
  v8::HandleScope scope(isolate);
  api::WebContents* api_contents = api::WebContents::From(contents);
  if (!api_contents) {
    // No need to emit any event if the WebContents is not available in JS.
    return PROCEED;
  }

  bool is_renderer_initiated = handle->IsRendererInitiated();

  // Chrome's internal pages always mark navigation as browser-initiated. Let's
  // ignore that.
  // https://source.chromium.org/chromium/chromium/src/+/main:content/browser/renderer_host/navigator.cc;l=883-892;drc=0c8ffbe78dc0ef2047849e45cefb3f621043e956
  if (!is_renderer_initiated &&
      ui::PageTransitionIsWebTriggerable(handle->GetPageTransition())) {
    auto* render_frame_host = contents->GetPrimaryMainFrame();
    auto* rfh_impl =
        static_cast<content::RenderFrameHostImpl*>(render_frame_host);
    is_renderer_initiated = rfh_impl && rfh_impl->web_ui();
  }

  if (is_renderer_initiated &&
      api_contents->EmitNavigationEvent("will-frame-navigate", handle)) {
    return CANCEL;
  }
  if (is_renderer_initiated && handle->IsInMainFrame() &&
      api_contents->EmitNavigationEvent("will-navigate", handle)) {
    return CANCEL;
  }
  return MaybeCheckNavigationSafety();
}

content::NavigationThrottle::ThrottleCheckResult
ElectronNavigationThrottle::WillRedirectRequest() {
  auto* handle = navigation_handle();
  auto* contents = handle->GetWebContents();
  if (!contents) {
    NOTREACHED();
  }

  v8::Isolate* isolate = JavascriptEnvironment::GetIsolate();
  v8::HandleScope scope(isolate);
  api::WebContents* api_contents = api::WebContents::From(contents);
  if (!api_contents) {
    // No need to emit any event if the WebContents is not available in JS.
    return PROCEED;
  }

  if (api_contents->EmitNavigationEvent("will-redirect", handle)) {
    return CANCEL;
  }
  return MaybeCheckNavigationSafety();
}

content::NavigationThrottle::ThrottleCheckResult
ElectronNavigationThrottle::MaybeCheckNavigationSafety() {
#if BUILDFLAG(ENABLE_CHERRY_BROWSER_APIS)
  auto* handle = navigation_handle();
  auto* contents = handle->GetWebContents();
  auto* api_contents = api::WebContents::From(contents);
  if (!contents || !api_contents)
    return PROCEED;

  auto* browser_context =
      static_cast<ElectronBrowserContext*>(contents->GetBrowserContext());
  if (!browser_context)
    return PROCEED;

  const auto& handler = browser_context->GetNavigationSafetyHandler();
  if (!handler)
    return PROCEED;

  browser_apis::NavigationSafetyDetails details;
  details.url = handle->GetURL();
  details.redirect_chain = handle->GetRedirectChain();
  details.web_contents_id = api_contents->ID();
  details.is_main_frame = handle->IsInPrimaryMainFrame();
  if (auto origin = handle->GetInitiatorOrigin())
    details.initiator_origin = origin->Serialize();

  browser_apis::InvokeAsyncDecisionHandler<
      browser_apis::NavigationSafetyDetails,
      browser_apis::NavigationSafetyDecision>(
      handler, details,
      base::BindOnce(&ElectronNavigationThrottle::OnNavigationSafetyDecision,
                     weak_factory_.GetWeakPtr()));
  return DEFER;
#else
  return PROCEED;
#endif
}

void ElectronNavigationThrottle::OnNavigationSafetyDecision(
    std::optional<browser_apis::NavigationSafetyDecision> decision) {
#if BUILDFLAG(ENABLE_CHERRY_BROWSER_APIS)
  auto* handle = navigation_handle();
  auto* contents = handle ? handle->GetWebContents() : nullptr;
  if (!decision) {
    CancelDeferredNavigation(CANCEL_AND_IGNORE);
    return;
  }

  if (decision->action == "block") {
    if (contents) {
      auto threat = browser_apis::ParseThreatType(decision->threat_type);
      if (threat != security_state::MALICIOUS_CONTENT_STATUS_NONE) {
        browser_apis::WebContentsSecurityOverride::SetThreatForUrl(
            contents, handle->GetURL(), threat);
      }
    }
    CancelDeferredNavigation(CANCEL_AND_IGNORE);
    return;
  }

  if (decision->action == "warn") {
    if (contents) {
      auto threat = browser_apis::ParseThreatType(decision->threat_type);
      if (threat == security_state::MALICIOUS_CONTENT_STATUS_NONE)
        threat = security_state::MALICIOUS_CONTENT_STATUS_SOCIAL_ENGINEERING;
      browser_apis::WebContentsSecurityOverride::SetThreatForUrl(
          contents, handle->GetURL(), threat);
    }
    Resume();
    return;
  }

  if (contents)
    browser_apis::WebContentsSecurityOverride::Clear(contents);
  Resume();
#else
  Resume();
#endif
}

}  // namespace electron
