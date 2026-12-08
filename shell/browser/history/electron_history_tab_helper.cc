// Copyright (c) 2026 Cherry Studio.
// Use of this source code is governed by the MIT license that can be
// found in the LICENSE file.

#include "shell/browser/history/electron_history_tab_helper.h"

#include "base/time/time.h"
#include "components/history/content/browser/history_context_helper.h"
#include "components/history/core/browser/history_service.h"
#include "components/history/core/browser/history_types.h"
#include "components/visitedlink/browser/partitioned_visitedlink_writer.h"
#include "content/public/browser/browser_context.h"
#include "content/public/browser/navigation_entry.h"
#include "content/public/browser/navigation_handle.h"
#include "content/public/browser/web_contents.h"
#include "net/http/http_response_headers.h"
#include "shell/browser/history/electron_history_service_factory.h"
#include "third_party/blink/public/mojom/loader/referrer.mojom.h"
#include "ui/base/page_transition_types.h"

namespace electron::history_api {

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
      navigation_handle->IsErrorPage()) {
    return;
  }

  const GURL& url = navigation_handle->GetURL();
  if (!CanAddHistoryUrl(url))
    return;

  auto* context = web_contents()->GetBrowserContext();
  if (auto* visited_service =
          ElectronVisitedLinkServiceFactory::GetForBrowserContext(context,
                                                                 false)) {
    if (visited_service->writer())
      visited_service->writer()->AddPseudoPartitionedVisitedLink(url);
  }

  auto* history_service =
      ElectronHistoryServiceFactory::GetForBrowserContext(context, false);
  if (!history_service)
    return;

  auto* entry = navigation_handle->GetNavigationEntry();
  const auto response_code_category =
      (navigation_handle->GetResponseHeaders() &&
       navigation_handle->GetResponseHeaders()->response_code() == 404)
          ? history::VisitResponseCodeCategory::k404
          : history::VisitResponseCodeCategory::kNot404;
  history::HistoryAddPageArgs args(
      url, base::Time::Now(), history::ContextIDForWebContents(web_contents()),
      entry ? entry->GetUniqueID() : 0, std::nullopt,
      navigation_handle->GetReferrer().url,
      navigation_handle->GetRedirectChain(),
      navigation_handle->GetPageTransition(), /*hidden=*/false,
      history::SOURCE_BROWSED, response_code_category,
      /*did_replace_entry=*/false,
      /*consider_for_ntp_most_visited=*/true,
      history::VisitContextEphemerality::kNotEphemeral);
  history_service->AddPage(args);
}

void ElectronHistoryTabHelper::TitleWasSet(content::NavigationEntry* entry) {
  if (!entry)
    return;
  auto* history_service = ElectronHistoryServiceFactory::GetForBrowserContext(
      web_contents()->GetBrowserContext(), false);
  if (!history_service)
    return;
  const GURL& url = entry->GetVirtualURL();
  if (CanAddHistoryUrl(url))
    history_service->SetPageTitle(url, entry->GetTitleForDisplay());
}

}  // namespace electron::history_api
