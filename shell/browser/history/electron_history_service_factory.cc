// Copyright (c) 2026 Cherry Studio.
// Use of this source code is governed by the MIT license that can be
// found in the LICENSE file.

#include "shell/browser/history/electron_history_service_factory.h"

#include <memory>
#include <utility>

#include "base/check.h"
#include "base/feature_list.h"
#include "base/functional/bind.h"
#include "base/memory/raw_ptr.h"
#include "base/memory/ref_counted.h"
#include "base/process/process.h"
#include "base/task/cancelable_task_tracker.h"
#include "components/history/content/browser/history_database_helper.h"
#include "components/history/core/browser/history_backend_client.h"
#include "components/history/core/browser/history_client.h"
#include "components/history/core/browser/history_database.h"
#include "components/history/core/browser/history_database_params.h"
#include "components/history/core/browser/history_db_task.h"
#include "components/history/core/browser/history_service.h"
#include "components/history/core/browser/history_types.h"
#include "components/history/core/browser/visit_delegate.h"
#include "components/keyed_service/content/browser_context_dependency_manager.h"
#include "components/version_info/channel.h"
#include "components/visitedlink/browser/partitioned_visitedlink_writer.h"
#include "components/visitedlink/browser/visitedlink_delegate.h"
#include "components/visitedlink/browser/visitedlink_event_listener.h"
#include "components/visitedlink/browser/visitedlink_writer.h"
#include "components/visitedlink/core/visited_link.h"
#include "content/public/browser/browser_context.h"
#include "content/public/browser/render_process_host.h"
#include "content/public/common/content_features.h"
#include "content/public/common/url_constants.h"
#include "net/base/schemeful_site.h"
#include "third_party/blink/public/common/features.h"
#include "url/gurl.h"
#include "url/origin.h"

namespace electron::history_api {

namespace {

class IterateUrlsDBTask final : public history::HistoryDBTask {
 public:
  explicit IterateUrlsDBTask(
      const scoped_refptr<visitedlink::VisitedLinkDelegate::URLEnumerator>&
          enumerator)
      : enumerator_(enumerator) {}

  ~IterateUrlsDBTask() override = default;

 private:
  bool RunOnDBThread(history::HistoryBackend* backend,
                     history::HistoryDatabase* db) override {
    bool success = false;
    if (db) {
      history::HistoryDatabase::URLEnumerator iter;
      if (db->InitURLEnumeratorForEverything(&iter)) {
        history::URLRow row;
        while (iter.GetNextURL(&row))
          enumerator_->OnURL(row.url());
        success = true;
      }
    }
    enumerator_->OnComplete(success);
    return true;
  }

  void DoneRunOnMainThread() override {}

  scoped_refptr<visitedlink::VisitedLinkDelegate::URLEnumerator> enumerator_;
};

class IterateVisitedLinkDBTask final : public history::HistoryDBTask {
 public:
  explicit IterateVisitedLinkDBTask(
      const scoped_refptr<
          visitedlink::VisitedLinkDelegate::VisitedLinkEnumerator>& enumerator)
      : enumerator_(enumerator) {}

  ~IterateVisitedLinkDBTask() override = default;

 private:
  bool RunOnDBThread(history::HistoryBackend* backend,
                     history::HistoryDatabase* db) override {
    bool success = false;
    if (db) {
      history::HistoryDatabase::VisitedLinkWithUrlEnumerator iter;
      if (db->InitVisitedLinkWithUrlEnumeratorForEverything(iter)) {
        history::VisitedLinkRow row;
        GURL link_url;
        while (iter.GetNextVisitedLink(row, link_url)) {
          enumerator_->OnVisitedLink(link_url,
                                     net::SchemefulSite(row.top_level_url),
                                     url::Origin::Create(row.frame_url));
        }
        success = true;
      }
    }
    enumerator_->OnVisitedLinkComplete(success);
    return true;
  }

  void DoneRunOnMainThread() override {}

  scoped_refptr<visitedlink::VisitedLinkDelegate::VisitedLinkEnumerator>
      enumerator_;
};

// Forwards VisitedLink table/salt updates to renderers that already existed
// when session.history.enable() lazily initializes HistoryService.
class LiveHostsVisitedLinkListener final
    : public visitedlink::PartitionedVisitedLinkWriter::Listener,
      public visitedlink::VisitedLinkWriter::Listener {
 public:
  explicit LiveHostsVisitedLinkListener(content::BrowserContext* context)
      : browser_context_(context) {}
  ~LiveHostsVisitedLinkListener() override = default;

  void AttachUnpartitionedWriter() {
    inner_ = std::make_unique<visitedlink::VisitedLinkEventListener>(
        browser_context_);
  }

  void AttachPartitionedWriter(
      visitedlink::PartitionedVisitedLinkWriter* writer) {
    inner_ = std::make_unique<visitedlink::VisitedLinkEventListener>(
        browser_context_, writer, /*is_pseudo_partitioned=*/false);
  }

  void NewTable(base::ReadOnlySharedMemoryRegion* table_region) override {
    if (!inner_)
      return;
    inner_->NewTable(table_region);
    if (seeded_existing_hosts_)
      return;
    seeded_existing_hosts_ = true;
    const bool non_guest_skips_pause =
        base::FeatureList::IsEnabled(
            features::kSkipIPCChannelPausingForNonGuests) &&
        !features::kSkipIPCChannelPausingForNonGuestsInternalWebUiOnly.Get();
    for (auto it = content::RenderProcessHost::AllHostsIterator();
         !it.IsAtEnd(); it.Advance()) {
      content::RenderProcessHost* rph = it.GetCurrentValue();
      if (!rph || rph->GetBrowserContext() != browser_context_ ||
          !rph->IsInitializedAndNotDead() || rph->IsDeletingSoon()) {
        continue;
      }
      const bool channel_paused_until_launch =
          rph->IsForGuestsOnly() || !non_guest_skips_pause;
      if (!channel_paused_until_launch || rph->GetProcess().IsValid()) {
        inner_->OnRenderProcessHostCreated(rph);
      }
    }
  }

  void Add(visitedlink::VisitedLinkCommon::Fingerprint fingerprint) override {
    if (inner_)
      inner_->Add(fingerprint);
  }

  void Reset(bool invalidate_hashes) override {
    if (inner_)
      inner_->Reset(invalidate_hashes);
  }

  void UpdateOriginSalts() override {
    if (inner_)
      inner_->UpdateOriginSalts();
  }

 private:
  raw_ptr<content::BrowserContext> browser_context_;
  std::unique_ptr<visitedlink::VisitedLinkEventListener> inner_;
  bool seeded_existing_hosts_ = false;
};

class ElectronVisitDelegate final : public history::VisitDelegate,
                                    public visitedlink::VisitedLinkDelegate {
 public:
  explicit ElectronVisitDelegate(content::BrowserContext* browser_context) {
    auto listener =
        std::make_unique<LiveHostsVisitedLinkListener>(browser_context);
    auto* raw_listener = listener.get();
    if (base::FeatureList::IsEnabled(
            blink::features::kPartitionVisitedLinkDatabaseWithSelfLinks)) {
      partitioned_writer_ =
          std::make_unique<visitedlink::PartitionedVisitedLinkWriter>(
              std::move(listener), this, /*suppress_build=*/false,
              /*default_table_size=*/0);
      raw_listener->AttachPartitionedWriter(partitioned_writer_.get());
    } else {
      raw_listener->AttachUnpartitionedWriter();
      visitedlink_writer_ = std::make_unique<visitedlink::VisitedLinkWriter>(
          listener.release(), this, /*persist_to_disk=*/true,
          /*suppress_rebuild=*/false,
          browser_context->GetPath().Append(FILE_PATH_LITERAL("Visited Links")),
          /*default_table_size=*/0);
    }
  }

  ~ElectronVisitDelegate() override = default;

  bool Init(history::HistoryService* history_service) override {
    DCHECK(history_service);
    history_service_ = history_service;
    if (partitioned_writer_)
      return partitioned_writer_->Init();
    DCHECK(visitedlink_writer_);
    return visitedlink_writer_->Init();
  }

  void AddURL(const GURL& url) override {
    if (visitedlink_writer_)
      visitedlink_writer_->AddURL(url);
  }

  void AddURLs(const std::vector<GURL>& urls) override {
    if (visitedlink_writer_)
      visitedlink_writer_->AddURLs(urls);
  }

  void DeleteURLs(const std::vector<GURL>& urls) override {
    if (visitedlink_writer_)
      visitedlink_writer_->DeleteURLs(urls);
  }

  void DeleteAllURLs() override {
    if (visitedlink_writer_)
      visitedlink_writer_->DeleteAllURLs();
  }

  void AddVisitedLink(const VisitedLink& link) override {
    if (partitioned_writer_)
      partitioned_writer_->AddVisitedLink(link);
  }

  void DeleteVisitedLinks(const std::vector<VisitedLink>& links) override {
    if (partitioned_writer_)
      partitioned_writer_->DeleteVisitedLinks(links);
  }

  void DeleteAllVisitedLinks() override {
    if (partitioned_writer_)
      partitioned_writer_->DeleteAllVisitedLinks();
  }

  std::optional<uint64_t> GetOrAddOriginSalt(
      const url::Origin& origin) override {
    return partitioned_writer_ ? partitioned_writer_->GetOrAddOriginSalt(origin)
                               : std::nullopt;
  }

  void RebuildTable(const scoped_refptr<URLEnumerator>& enumerator) override {
    DCHECK(history_service_);
    history_service_->ScheduleDBTask(
        FROM_HERE, std::make_unique<IterateUrlsDBTask>(enumerator),
        &task_tracker_);
  }

  void BuildVisitedLinkTable(
      const scoped_refptr<VisitedLinkEnumerator>& enumerator) override {
    DCHECK(history_service_);
    history_service_->ScheduleDBTask(
        FROM_HERE, std::make_unique<IterateVisitedLinkDBTask>(enumerator),
        &task_tracker_);
  }

 private:
  raw_ptr<history::HistoryService> history_service_ = nullptr;
  std::unique_ptr<visitedlink::PartitionedVisitedLinkWriter>
      partitioned_writer_;
  std::unique_ptr<visitedlink::VisitedLinkWriter> visitedlink_writer_;
  base::CancelableTaskTracker task_tracker_;
};

class ElectronHistoryClient final : public history::HistoryClient {
 public:
  ElectronHistoryClient() = default;
  ~ElectronHistoryClient() override = default;

  void OnHistoryServiceCreated(
      history::HistoryService* history_service) override {}
  void Shutdown() override {}

  history::CanAddURLCallback GetThreadSafeCanAddURLCallback() const override {
    return base::BindRepeating(&CanAddHistoryUrl);
  }

  void NotifyProfileError(sql::InitStatus init_status,
                          const std::string& diagnostics) override {}

  std::unique_ptr<history::HistoryBackendClient> CreateBackendClient()
      override {
    return nullptr;
  }

  void UpdateBookmarkLastUsedTime(int64_t bookmark_node_id,
                                  base::Time time) override {}
};

}  // namespace

bool CanAddHistoryUrl(const GURL& url) {
  if (!url.is_valid())
    return false;
  if (url.SchemeIs(content::kChromeUIScheme) ||
      url.SchemeIs(content::kChromeDevToolsScheme) ||
      url.SchemeIs(url::kAboutScheme) || url.SchemeIs(url::kJavaScriptScheme) ||
      url.SchemeIs(url::kDataScheme)) {
    return false;
  }
  return url.SchemeIsHTTPOrHTTPS() || url.SchemeIsFile();
}

// static
history::HistoryService* ElectronHistoryServiceFactory::GetForBrowserContext(
    content::BrowserContext* context,
    bool create) {
  if (!context || context->IsOffTheRecord())
    return nullptr;
  return static_cast<history::HistoryService*>(
      GetInstance()->GetServiceForBrowserContext(context, create));
}

// static
ElectronHistoryServiceFactory* ElectronHistoryServiceFactory::GetInstance() {
  static base::NoDestructor<ElectronHistoryServiceFactory> instance;
  return instance.get();
}

ElectronHistoryServiceFactory::ElectronHistoryServiceFactory()
    : BrowserContextKeyedServiceFactory(
          "ElectronHistoryService",
          BrowserContextDependencyManager::GetInstance()) {}

ElectronHistoryServiceFactory::~ElectronHistoryServiceFactory() = default;

std::unique_ptr<KeyedService>
ElectronHistoryServiceFactory::BuildServiceInstanceForBrowserContext(
    content::BrowserContext* context) const {
  auto service = std::make_unique<history::HistoryService>(
      std::make_unique<ElectronHistoryClient>(),
      std::make_unique<ElectronVisitDelegate>(context), nullptr, nullptr);
  service->Init(history::HistoryDatabaseParamsForPath(
      context->GetPath(), version_info::Channel::UNKNOWN));
  return service;
}

content::BrowserContext* ElectronHistoryServiceFactory::GetBrowserContextToUse(
    content::BrowserContext* context) const {
  return context && !context->IsOffTheRecord() ? context : nullptr;
}

}  // namespace electron::history_api
