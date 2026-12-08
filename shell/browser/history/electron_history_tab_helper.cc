// Copyright (c) 2026 Cherry Studio.
// Use of this source code is governed by the MIT license that can be
// found in the LICENSE file.

#include "shell/browser/history/electron_history_tab_helper.h"

#include <optional>
#include <string>

#include "base/time/time.h"
#include "components/history/content/browser/history_context_helper.h"
#include "components/history/core/browser/history_service.h"
#include "components/history/core/browser/history_types.h"
#include "content/public/browser/browser_context.h"
#include "content/public/browser/navigation_controller.h"
#include "content/public/browser/navigation_entry.h"
#include "content/public/browser/navigation_handle.h"
#include "content/public/browser/reload_type.h"
#include "content/public/browser/web_contents.h"
#include "content/public/common/page_type.h"
#include "net/http/http_response_headers.h"
#include "shell/browser/api/electron_api_web_contents.h"
#include "shell/browser/electron_browser_context.h"
#include "shell/browser/history/electron_history_service_factory.h"
#include "third_party/blink/public/mojom/loader/referrer.mojom.h"
#include "ui/base/page_transition_types.h"

namespace electron::history_api {

namespace {

constexpr int kMaxTitleChangesPerNavigation = 10;

bool ShouldRecordForWebContents(content::WebContents* wc,
                                ElectronBrowserContext** out_context) {
  if (!wc)
    return false;
  auto* context = static_cast<ElectronBrowserContext*>(wc->GetBrowserContext());
  if (!context || context->IsOffTheRecord() || !context->IsHistoryEnabled())
    return false;
  if (auto* api_wc = electron::api::WebContents::From(wc);
      api_wc && api_wc->is_guest() && !context->ShouldRecordWebviewHistory()) {
    return false;
  }
  if (out_context)
    *out_context = context;
  return true;
}

}  // namespace

WEB_CONTENTS_USER_DATA_KEY_IMPL(ElectronHistoryTabHelper);

ElectronHistoryTabHelper::ElectronHistoryTabHelper(
    content::WebContents* web_contents)
    : content::WebContentsUserData<ElectronHistoryTabHelper>(*web_contents),
      content::WebContentsObserver(web_contents) {}

ElectronHistoryTabHelper::~ElectronHistoryTabHelper() = default;

void ElectronHistoryTabHelper::DidFinishNavigation(
    content::NavigationHandle* navigation_handle) {
  if (!navigation_handle->HasCommitted() ||
      !navigation_handle->IsInPrimaryMainFrame() ||
      navigation_handle->IsErrorPage() ||
      !navigation_handle->ShouldUpdateHistory()) {
    return;
  }

  num_title_changes_ = 0;

  ElectronBrowserContext* context = nullptr;
  if (!ShouldRecordForWebContents(web_contents(), &context))
    return;

  auto* entry = navigation_handle->GetNavigationEntry();
  const GURL& url = (entry && entry->GetVirtualURL().is_valid())
                        ? entry->GetVirtualURL()
                        : navigation_handle->GetURL();
  if (!CanAddHistoryUrl(url))
    return;

  auto* history_service =
      ElectronHistoryServiceFactory::GetForBrowserContext(context, false);
  if (!history_service)
    return;

  const auto response_code_category =
      (navigation_handle->GetResponseHeaders() &&
       navigation_handle->GetResponseHeaders()->response_code() == 404)
          ? history::VisitResponseCodeCategory::k404
          : history::VisitResponseCodeCategory::kNot404;

  std::optional<std::u16string> title;
  if (entry &&
      (navigation_handle->IsSameDocument() ||
       navigation_handle->GetReloadType() != content::ReloadType::NONE)) {
    title = entry->GetTitleForDisplay();
  }

  std::optional<GURL> top_level_url;
  if (const GURL& prev_url =
          navigation_handle->GetPreviousPrimaryMainFrameURL();
      prev_url.is_valid()) {
    top_level_url = prev_url;
  } else if (ui::PageTransitionCoreTypeIs(
                 navigation_handle->GetPageTransition(),
                 ui::PAGE_TRANSITION_LINK) &&
             web_contents()->HasLiveOriginalOpenerChain()) {
    if (content::WebContents* opener =
            web_contents()->GetFirstWebContentsInLiveOriginalOpenerChain()) {
      const GURL& opener_url = opener->GetLastCommittedURL();
      if (opener_url.is_valid())
        top_level_url = opener_url;
    }
  }

  std::optional<GURL> frame_url;
  if (navigation_handle->GetInitiatorOrigin().has_value()) {
    frame_url = navigation_handle->GetInitiatorOrigin()->GetURL();
  }
  if (!frame_url.has_value() || !frame_url->is_valid()) {
    const GURL& referrer_url = navigation_handle->GetReferrer().url;
    if (referrer_url.is_valid())
      frame_url = referrer_url;
  }

  const base::Time visit_time = (entry && !entry->GetTimestamp().is_null())
                                    ? entry->GetTimestamp()
                                    : base::Time::Now();
  history::HistoryAddPageArgs args(
      url, visit_time, history::ContextIDForWebContents(web_contents()),
      entry ? entry->GetUniqueID() : 0, navigation_handle->GetNavigationId(),
      navigation_handle->GetReferrer().url,
      navigation_handle->GetRedirectChain(),
      navigation_handle->GetPageTransition(), /*hidden=*/false,
      history::SOURCE_BROWSED, response_code_category,
      navigation_handle->DidReplaceEntry(),
      /*consider_for_ntp_most_visited=*/true,
      history::VisitContextEphemerality::kNotEphemeral, std::move(title),
      top_level_url, frame_url);
  history_service->AddPage(args);
}

void ElectronHistoryTabHelper::TitleWasSet(content::NavigationEntry* entry) {
  if (!entry || num_title_changes_ >= kMaxTitleChangesPerNavigation)
    return;
  if (entry != web_contents()->GetController().GetLastCommittedEntry() ||
      entry->GetPageType() == content::PAGE_TYPE_ERROR)
    return;

  ElectronBrowserContext* context = nullptr;
  if (!ShouldRecordForWebContents(web_contents(), &context))
    return;

  auto* history_service =
      ElectronHistoryServiceFactory::GetForBrowserContext(context, false);
  if (!history_service)
    return;

  const GURL& url = entry->GetVirtualURL();
  if (CanAddHistoryUrl(url)) {
    ++num_title_changes_;
    history_service->SetPageTitle(url, entry->GetTitleForDisplay());
  }
}

}  // namespace electron::history_api
