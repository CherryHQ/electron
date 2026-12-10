// Copyright (c) 2015 GitHub, Inc.
// Use of this source code is governed by the MIT license that can be
// found in the LICENSE file.

#include "shell/browser/electron_navigation_throttle.h"

#include <optional>
#include <utility>
#include <vector>

#include "content/browser/renderer_host/render_frame_host_impl.h"  // nogncheck
#include "content/public/browser/browser_task_traits.h"
#include "content/public/browser/browser_thread.h"
#include "content/public/browser/navigation_handle.h"
#include "content/public/browser/web_contents.h"
#include "electron/buildflags/buildflags.h"
#include "shell/browser/api/electron_api_web_contents.h"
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

  const base::WeakPtr<ElectronNavigationThrottle> weak_self =
      weak_factory_.GetWeakPtr();

  if (is_renderer_initiated &&
      api_contents->EmitNavigationEvent("will-frame-navigate", handle)) {
    return CANCEL;
  }
  if (!weak_self)
    return CANCEL_AND_IGNORE;

  if (is_renderer_initiated && handle->IsInMainFrame() &&
      api_contents->EmitNavigationEvent("will-navigate", handle)) {
    return CANCEL;
  }
  if (!weak_self)
    return CANCEL_AND_IGNORE;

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

  const base::WeakPtr<ElectronNavigationThrottle> weak_self =
      weak_factory_.GetWeakPtr();

  if (api_contents->EmitNavigationEvent("will-redirect", handle)) {
    return CANCEL;
  }
  if (!weak_self)
    return CANCEL_AND_IGNORE;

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

  auto handler = browser_context->GetNavigationSafetyHandler();
  if (!handler)
    return PROCEED;

  browser_apis::NavigationSafetyDetails details;
  details.url = handle->GetURL();
  details.redirect_chain = handle->GetRedirectChain();
  details.web_contents_id = api_contents->ID();
  details.is_main_frame = handle->IsInPrimaryMainFrame();
  if (auto origin = handle->GetInitiatorOrigin())
    details.initiator_origin = origin->Serialize();

  const base::WeakPtr<ElectronNavigationThrottle> weak_self =
      weak_factory_.GetWeakPtr();
  in_safety_check_ = true;
  sync_safety_result_.reset();
  handler.Run(
      details,
      base::BindOnce(&ElectronNavigationThrottle::OnNavigationSafetyDecision,
                     weak_self));
  if (!weak_self)
    return CANCEL_AND_IGNORE;
  in_safety_check_ = false;
  if (sync_safety_result_.has_value()) {
    ThrottleCheckResult sync_result =
        std::exchange(sync_safety_result_, std::nullopt).value();
    if (sync_result.action() == PROCEED)
      return sync_result;
    // Defer synchronous cancellations by one UI tick so a re-entrant loadURL
    // from DidStopLoading() never leaves the new NavigationRequest in
    // CANCELING while FrameTreeNode::ResetNavigationRequest() is unwinding.
    content::GetUIThreadTaskRunner({})->PostTask(
        FROM_HERE,
        base::BindOnce(
            &ElectronNavigationThrottle::FinishDeferredSafetyNavigation,
            weak_factory_.GetWeakPtr(), sync_result));
    return DEFER;
  }
  return DEFER;
#else
  return PROCEED;
#endif
}

void ElectronNavigationThrottle::FinishDeferredSafetyNavigation(
    ThrottleCheckResult result) {
  if (result.action() == PROCEED) {
    Resume();
  } else {
    CancelDeferredNavigation(result);
  }
}

void ElectronNavigationThrottle::OnNavigationSafetyDecision(
    std::optional<browser_apis::NavigationSafetyDecision> decision) {
#if BUILDFLAG(ENABLE_CHERRY_BROWSER_APIS)
  auto* handle = navigation_handle();
  auto* contents = handle ? handle->GetWebContents() : nullptr;
  const bool is_primary_main = handle && handle->IsInPrimaryMainFrame();

  ThrottleCheckResult result = PROCEED;
  if (!decision || decision->action == "block") {
    if (contents && is_primary_main) {
      browser_apis::WebContentsSecurityOverride::
          ClearPendingThreatForNavigation(contents, handle->GetNavigationId());
    }
    result = CANCEL_AND_IGNORE;
  } else if (decision->action == "warn") {
    if (contents && is_primary_main) {
      auto threat = browser_apis::ParseThreatType(decision->threat_type);
      if (threat == security_state::MALICIOUS_CONTENT_STATUS_NONE)
        threat = security_state::MALICIOUS_CONTENT_STATUS_SOCIAL_ENGINEERING;
      browser_apis::WebContentsSecurityOverride::SetPendingThreatForNavigation(
          contents, handle->GetNavigationId(), threat);
    }
    result = PROCEED;
  } else if (contents && is_primary_main) {
    browser_apis::WebContentsSecurityOverride::ClearPendingThreatForNavigation(
        contents, handle->GetNavigationId());
  }

  if (in_safety_check_) {
    sync_safety_result_ = result;
    return;
  }

  // Defer by one UI tick even after DEFER so microtask drains inside a
  // re-entrant DidStopLoading() never settle NavigationRequest mid-unwind.
  content::GetUIThreadTaskRunner({})->PostTask(
      FROM_HERE,
      base::BindOnce(
          &ElectronNavigationThrottle::FinishDeferredSafetyNavigation,
          weak_factory_.GetWeakPtr(), result));
#else
  if (in_safety_check_) {
    sync_safety_result_ = PROCEED;
    return;
  }
  content::GetUIThreadTaskRunner({})->PostTask(
      FROM_HERE,
      base::BindOnce(
          &ElectronNavigationThrottle::FinishDeferredSafetyNavigation,
          weak_factory_.GetWeakPtr(), PROCEED));
#endif
}

}  // namespace electron
