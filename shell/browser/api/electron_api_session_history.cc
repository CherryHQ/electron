// Copyright (c) 2026 Cherry Studio.
// Use of this source code is governed by the MIT license that can be
// found in the LICENSE file.

#include "shell/browser/api/electron_api_session_history.h"

#include <algorithm>
#include <cmath>
#include <string>
#include <utility>
#include <vector>

#include "base/functional/bind.h"
#include "base/strings/string_number_conversions.h"
#include "base/strings/utf_string_conversions.h"
#include "base/time/time.h"
#include "components/history/core/browser/history_types.h"
#include "components/history/core/browser/url_row.h"
#include "components/visitedlink/browser/partitioned_visitedlink_writer.h"
#include "content/public/browser/web_contents.h"
#include "gin/arguments.h"
#include "gin/object_template_builder.h"
#include "shell/browser/api/electron_api_web_contents.h"
#include "shell/browser/electron_browser_context.h"
#include "shell/browser/history/electron_history_service_factory.h"
#include "shell/browser/history/electron_history_tab_helper.h"
#include "shell/common/gin_converters/browser_apis_converter.h"
#include "shell/common/gin_converters/gurl_converter.h"
#include "shell/common/gin_converters/std_converter.h"
#include "shell/common/gin_helper/dictionary.h"
#include "shell/common/gin_helper/promise.h"
#include "shell/common/gin_helper/wrappable_pointer_tags.h"
#include "v8/include/cppgc/allocation.h"
#include "v8/include/v8-cppgc.h"

namespace electron::api {

namespace {

browser_apis::HistoryItemInfo ToHistoryItemInfo(const history::URLRow& row) {
  browser_apis::HistoryItemInfo item;
  item.id = base::NumberToString(row.id());
  item.url = row.url();
  item.title = row.title();
  item.last_visit_time = row.last_visit().InMillisecondsFSinceUnixEpoch();
  item.visit_count = row.visit_count();
  item.typed_count = row.typed_count();
  return item;
}

double ComputeFrecencyScore(const history::URLRow& row,
                            base::Time now,
                            const std::u16string& prefix_lower) {
  const double age_days =
      std::max(0.0, (now - row.last_visit()).InSecondsF() / 86400.0);
  const double recency_weight = 100.0 * std::exp(-0.07 * age_days);
  const double frequency_weight =
      static_cast<double>(row.typed_count()) * 40.0 +
      static_cast<double>(row.visit_count()) * 8.0;
  double match_bonus = 0.0;
  if (!prefix_lower.empty()) {
    const std::string url_spec = base::ToLowerASCII(row.url().spec());
    const std::string prefix_ascii =
        base::ToLowerASCII(base::UTF16ToUTF8(prefix_lower));
    if (url_spec.starts_with(prefix_ascii) ||
        base::ToLowerASCII(row.url().GetHost()).starts_with(prefix_ascii)) {
      match_bonus = 120.0;
    }
  }
  return recency_weight + frequency_weight + match_bonus;
}

}  // namespace

gin::WrapperInfo SessionHistory::kWrapperInfo =
    electron::MakeWrapperInfo(electron::kElectronSessionHistory);

// static
SessionHistory* SessionHistory::Create(
    v8::Isolate* isolate,
    ElectronBrowserContext* browser_context) {
  return cppgc::MakeGarbageCollected<SessionHistory>(
      isolate->GetCppHeap()->GetAllocationHandle(), browser_context);
}

SessionHistory::SessionHistory(ElectronBrowserContext* browser_context)
    : browser_context_(browser_context) {}

SessionHistory::~SessionHistory() {
  observation_.Reset();
}

gin::ObjectTemplateBuilder SessionHistory::GetObjectTemplateBuilder(
    v8::Isolate* isolate) {
  return gin_helper::EventEmitterMixin<
             SessionHistory>::GetObjectTemplateBuilder(isolate)
      .SetMethod("enable", &SessionHistory::Enable)
      .SetMethod("query", &SessionHistory::Query)
      .SetMethod("autocomplete", &SessionHistory::Autocomplete)
      .SetMethod("getVisits", &SessionHistory::GetVisits)
      .SetMethod("addUrl", &SessionHistory::AddUrl)
      .SetMethod("deleteUrl", &SessionHistory::DeleteUrl)
      .SetMethod("deleteRange", &SessionHistory::DeleteRange)
      .SetMethod("deleteAll", &SessionHistory::DeleteAll);
}

const gin::WrapperInfo* SessionHistory::wrapper_info() const {
  return &kWrapperInfo;
}

const char* SessionHistory::GetHumanReadableName() const {
  return "Electron / SessionHistory";
}

history::HistoryService* SessionHistory::EnsureHistoryService() {
  if (!browser_context_ || browser_context_->IsOffTheRecord() ||
      !browser_context_->IsHistoryEnabled()) {
    return nullptr;
  }
  auto* history_service = history_api::ElectronHistoryServiceFactory::GetForBrowserContext(
      browser_context_, /*create=*/true);
  history_api::ElectronVisitedLinkServiceFactory::GetForBrowserContext(
      browser_context_, /*create=*/true);
  if (history_service && !observation_.IsObservingSource(history_service))
    observation_.Observe(history_service);
  return history_service;
}

void SessionHistory::Enable(gin::Arguments* args) {
  if (!browser_context_ || browser_context_->IsOffTheRecord())
    return;

  bool record_webviews = true;
  gin_helper::Dictionary options;
  if (args->GetNext(&options))
    options.Get("recordWebviews", &record_webviews);

  browser_context_->EnableHistory(record_webviews);
  EnsureHistoryService();

  for (auto* wc : WebContents::GetWebContentsList()) {
    if (!wc || !wc->web_contents() ||
        wc->web_contents()->GetBrowserContext() != browser_context_) {
      continue;
    }
    if (wc->is_guest() && !record_webviews)
      continue;
    history_api::ElectronHistoryTabHelper::CreateForWebContents(
        wc->web_contents());
  }
}

v8::Local<v8::Promise> SessionHistory::Query(v8::Isolate* isolate,
                                             gin::Arguments* args) {
  gin_helper::Promise<std::vector<browser_apis::HistoryItemInfo>> promise(
      isolate);
  v8::Local<v8::Promise> handle = promise.GetHandle();

  browser_apis::HistoryQueryOptions parsed;
  v8::Local<v8::Value> options_val;
  if (args->GetNext(&options_val) &&
      !gin::ConvertFromV8(isolate, options_val, &parsed)) {
    promise.RejectWithErrorMessage("Invalid history query options");
    return handle;
  }

  auto* history_service = EnsureHistoryService();
  if (!history_service) {
    promise.Resolve(std::vector<browser_apis::HistoryItemInfo>{});
    return handle;
  }

  history::QueryOptions query_options;
  if (parsed.start_time)
    query_options.begin_time = *parsed.start_time;
  if (parsed.end_time)
    query_options.end_time = *parsed.end_time;
  query_options.max_count = std::clamp(parsed.max_results, 1, 5000);

  history_service->QueryHistory(
      parsed.text, query_options,
      base::BindOnce(
          [](gin_helper::Promise<std::vector<browser_apis::HistoryItemInfo>>
                 promise,
             history::QueryResults results) {
            std::vector<browser_apis::HistoryItemInfo> items;
            items.reserve(results.size());
            for (const auto& row : results)
              items.push_back(ToHistoryItemInfo(row));
            promise.Resolve(items);
          },
          std::move(promise)),
      &task_tracker_);

  return handle;
}

v8::Local<v8::Promise> SessionHistory::Autocomplete(v8::Isolate* isolate,
                                                    const std::string& prefix,
                                                    gin::Arguments* args) {
  gin_helper::Promise<std::vector<browser_apis::HistoryItemInfo>> promise(
      isolate);
  v8::Local<v8::Promise> handle = promise.GetHandle();

  int max_results = 10;
  args->GetNext(&max_results);
  max_results = std::clamp(max_results, 1, 100);

  auto* history_service = EnsureHistoryService();
  if (!history_service) {
    promise.Resolve(std::vector<browser_apis::HistoryItemInfo>{});
    return handle;
  }

  const std::u16string query_text = base::UTF8ToUTF16(prefix);
  history::QueryOptions query_options;
  query_options.max_count = std::max(max_results * 5, 50);

  history_service->QueryHistory(
      query_text, query_options,
      base::BindOnce(
          [](gin_helper::Promise<std::vector<browser_apis::HistoryItemInfo>>
                 promise,
             std::u16string query_text, int max_results,
             history::QueryResults results) {
            const base::Time now = base::Time::Now();
            struct ScoredRow {
              double score;
              browser_apis::HistoryItemInfo item;
            };
            std::vector<ScoredRow> scored;
            scored.reserve(results.size());
            for (const auto& row : results) {
              scored.push_back(
                  {ComputeFrecencyScore(row, now, query_text),
                   ToHistoryItemInfo(row)});
            }
            std::sort(scored.begin(), scored.end(),
                      [](const ScoredRow& a, const ScoredRow& b) {
                        return a.score > b.score;
                      });
            if (static_cast<int>(scored.size()) > max_results)
              scored.resize(max_results);

            std::vector<browser_apis::HistoryItemInfo> items;
            items.reserve(scored.size());
            for (auto& entry : scored)
              items.push_back(std::move(entry.item));
            promise.Resolve(items);
          },
          std::move(promise), query_text, max_results),
      &task_tracker_);

  return handle;
}

v8::Local<v8::Promise> SessionHistory::GetVisits(v8::Isolate* isolate,
                                                 const GURL& url) {
  gin_helper::Promise<std::vector<browser_apis::HistoryVisitInfo>> promise(
      isolate);
  v8::Local<v8::Promise> handle = promise.GetHandle();

  auto* history_service = EnsureHistoryService();
  if (!history_service || !url.is_valid()) {
    promise.Resolve(std::vector<browser_apis::HistoryVisitInfo>{});
    return handle;
  }

  history_service->QueryURLAndVisits(
      url, history::VisitQuery404sPolicy::kInclude404s,
      base::BindOnce(
          [](gin_helper::Promise<std::vector<browser_apis::HistoryVisitInfo>>
                 promise,
             history::QueryURLAndVisitsResult result) {
            std::vector<browser_apis::HistoryVisitInfo> visits;
            if (!result.success) {
              promise.Resolve(visits);
              return;
            }
            visits.reserve(result.visits.size());
            for (const auto& visit : result.visits) {
              browser_apis::HistoryVisitInfo info;
              info.visit_id = base::NumberToString(visit.visit_id);
              info.visit_time =
                  visit.visit_time.InMillisecondsFSinceUnixEpoch();
              info.transition =
                  browser_apis::PageTransitionToString(visit.transition);
              if (visit.referring_visit != 0) {
                info.referring_visit_id =
                    base::NumberToString(visit.referring_visit);
              }
              visits.push_back(std::move(info));
            }
            promise.Resolve(visits);
          },
          std::move(promise)),
      &task_tracker_);

  return handle;
}

v8::Local<v8::Promise> SessionHistory::AddUrl(v8::Isolate* isolate,
                                              gin::Arguments* args) {
  gin_helper::Promise<void> promise(isolate);
  v8::Local<v8::Promise> handle = promise.GetHandle();

  browser_apis::HistoryAddUrlOptions parsed;
  v8::Local<v8::Value> entry_val;
  if (!args->GetNext(&entry_val) ||
      !gin::ConvertFromV8(isolate, entry_val, &parsed)) {
    promise.RejectWithErrorMessage("Invalid history entry");
    return handle;
  }

  auto* history_service = EnsureHistoryService();
  if (!history_service || !history_api::CanAddHistoryUrl(parsed.url)) {
    promise.Resolve();
    return handle;
  }

  const base::Time visit_time = parsed.visit_time.value_or(base::Time::Now());
  history_service->AddPage(
      parsed.url, visit_time, /*context_id=*/0, 0, GURL(),
      history::RedirectList(),
      browser_apis::StringToPageTransition(parsed.transition),
      history::SOURCE_EXTENSION, history::VisitResponseCodeCategory::kNot404,
      /*did_replace_entry=*/false);
  if (!parsed.title.empty())
    history_service->SetPageTitle(parsed.url, parsed.title);

  if (auto* visited_service =
          history_api::ElectronVisitedLinkServiceFactory::GetForBrowserContext(
              browser_context_, false)) {
    if (visited_service->writer())
      visited_service->writer()->AddPseudoPartitionedVisitedLink(parsed.url);
  }

  promise.Resolve();
  return handle;
}

v8::Local<v8::Promise> SessionHistory::DeleteUrl(v8::Isolate* isolate,
                                                 const GURL& url) {
  gin_helper::Promise<void> promise(isolate);
  v8::Local<v8::Promise> handle = promise.GetHandle();

  auto* history_service = EnsureHistoryService();
  if (!history_service || !url.is_valid()) {
    promise.Resolve();
    return handle;
  }

  history_service->DeleteURLs({url});
  promise.Resolve();
  return handle;
}

v8::Local<v8::Promise> SessionHistory::DeleteRange(v8::Isolate* isolate,
                                                   double start_time_ms,
                                                   double end_time_ms) {
  gin_helper::Promise<void> promise(isolate);
  v8::Local<v8::Promise> handle = promise.GetHandle();

  auto* history_service = EnsureHistoryService();
  if (!history_service) {
    promise.Resolve();
    return handle;
  }

  const base::Time begin =
      base::Time::FromMillisecondsSinceUnixEpoch(start_time_ms);
  const base::Time end =
      base::Time::FromMillisecondsSinceUnixEpoch(end_time_ms);
  history_service->ExpireHistoryBetween(
      /*restrict_urls=*/{}, /*restrict_app_id=*/std::nullopt, begin, end,
      /*user_initiated=*/true,
      base::BindOnce(gin_helper::Promise<void>::ResolvePromise,
                     std::move(promise)),
      &task_tracker_);

  return handle;
}

v8::Local<v8::Promise> SessionHistory::DeleteAll(v8::Isolate* isolate) {
  gin_helper::Promise<void> promise(isolate);
  v8::Local<v8::Promise> handle = promise.GetHandle();

  auto* history_service = EnsureHistoryService();
  if (!history_service) {
    promise.Resolve();
    return handle;
  }

  history_service->ExpireHistoryBetween(
      /*restrict_urls=*/{}, /*restrict_app_id=*/std::nullopt, base::Time(),
      base::Time::Max(), /*user_initiated=*/true,
      base::BindOnce(gin_helper::Promise<void>::ResolvePromise,
                     std::move(promise)),
      &task_tracker_);

  return handle;
}

void SessionHistory::OnURLVisited(
    history::HistoryService* history_service,
    const history::VisitedURLInfo& visited_url_info) {
  Emit("visited", ToHistoryItemInfo(visited_url_info.url_row));
}

void SessionHistory::OnHistoryDeletions(
    history::HistoryService* history_service,
    const history::DeletionInfo& deletion_info) {
  if (auto* visited_service =
          history_api::ElectronVisitedLinkServiceFactory::GetForBrowserContext(
              browser_context_, false)) {
    if (auto* writer = visited_service->writer()) {
      if (deletion_info.IsAllHistory()) {
        writer->DeleteAllVisitedLinks();
      } else {
        std::vector<GURL> deleted_urls;
        deleted_urls.reserve(deletion_info.deleted_rows().size());
        for (const auto& row : deletion_info.deleted_rows())
          deleted_urls.push_back(row.url());
        if (!deleted_urls.empty())
          writer->DeletePseudoPartitionedVisitedLinks(deleted_urls);
      }
    }
  }

  browser_apis::HistoryVisitRemovedInfo info;
  info.all_history = deletion_info.IsAllHistory();
  if (!info.all_history) {
    info.urls.reserve(deletion_info.deleted_rows().size());
    for (const auto& row : deletion_info.deleted_rows())
      info.urls.push_back(row.url());
  }
  Emit("visit-removed", info);
}

void SessionHistory::HistoryServiceBeingDeleted(
    history::HistoryService* history_service) {
  observation_.Reset();
}

}  // namespace electron::api
