// Copyright (c) 2026 Cherry Studio.
// Use of this source code is governed by the MIT license that can be
// found in the LICENSE file.

#include "shell/browser/history/electron_history_service_factory.h"

#include <utility>

#include "base/functional/bind.h"
#include "base/task/cancelable_task_tracker.h"
#include "components/history/content/browser/history_database_helper.h"
#include "components/history/core/browser/history_backend_client.h"
#include "components/history/core/browser/history_client.h"
#include "components/history/core/browser/history_database_params.h"
#include "components/history/core/browser/history_service.h"
#include "components/history/core/browser/history_types.h"
#include "components/history/core/browser/visit_delegate.h"
#include "components/keyed_service/content/browser_context_dependency_manager.h"
#include "components/version_info/channel.h"
#include "components/visitedlink/browser/partitioned_visitedlink_writer.h"
#include "components/visitedlink/browser/visitedlink_delegate.h"
#include "content/public/browser/browser_context.h"
#include "content/public/common/url_constants.h"
#include "net/base/schemeful_site.h"
#include "url/gurl.h"
#include "url/origin.h"

namespace electron::history_api {

namespace {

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
      url.SchemeIs(url::kAboutScheme) ||
      url.SchemeIs(url::kJavaScriptScheme) || url.SchemeIs(url::kDataScheme)) {
    return false;
  }
  return url.SchemeIsHTTPOrHTTPS() || url.SchemeIsFile();
}

class ElectronVisitedLinkService::Delegate final
    : public visitedlink::VisitedLinkDelegate {
 public:
  explicit Delegate(content::BrowserContext* context) : context_(context) {}
  ~Delegate() override = default;

  void RebuildTable(
      const scoped_refptr<URLEnumerator>& enumerator) override {
    auto* history_service =
        ElectronHistoryServiceFactory::GetForBrowserContext(context_, false);
    if (!history_service) {
      enumerator->OnComplete(true);
      return;
    }
    history_service->QueryHistory(
        std::u16string(), history::QueryOptions(),
        base::BindOnce(
            [](scoped_refptr<URLEnumerator> enumerator,
               history::QueryResults results) {
              for (const auto& row : results)
                enumerator->OnURL(row.url());
              enumerator->OnComplete(true);
            },
            enumerator),
        &task_tracker_);
  }

  void BuildVisitedLinkTable(
      const scoped_refptr<VisitedLinkEnumerator>& enumerator) override {
    auto* history_service =
        ElectronHistoryServiceFactory::GetForBrowserContext(context_, false);
    if (!history_service) {
      enumerator->OnVisitedLinkComplete(true);
      return;
    }
    history_service->QueryHistory(
        std::u16string(), history::QueryOptions(),
        base::BindOnce(
            [](scoped_refptr<VisitedLinkEnumerator> enumerator,
               history::QueryResults results) {
              for (const auto& row : results) {
                const GURL& url = row.url();
                enumerator->OnVisitedLink(url, net::SchemefulSite(url),
                                          url::Origin::Create(url));
              }
              enumerator->OnVisitedLinkComplete(true);
            },
            enumerator),
        &task_tracker_);
  }

 private:
  raw_ptr<content::BrowserContext> context_;
  base::CancelableTaskTracker task_tracker_;
};

ElectronVisitedLinkService::ElectronVisitedLinkService(
    content::BrowserContext* context)
    : delegate_(std::make_unique<Delegate>(context)),
      writer_(std::make_unique<visitedlink::PartitionedVisitedLinkWriter>(
          context,
          delegate_.get(),
          /*use_constant_salt=*/true)) {
  writer_->Init();
}

ElectronVisitedLinkService::~ElectronVisitedLinkService() = default;

// static
ElectronVisitedLinkService*
ElectronVisitedLinkServiceFactory::GetForBrowserContext(
    content::BrowserContext* context,
    bool create) {
  if (!context || context->IsOffTheRecord())
    return nullptr;
  return static_cast<ElectronVisitedLinkService*>(
      GetInstance()->GetServiceForBrowserContext(context, create));
}

// static
ElectronVisitedLinkServiceFactory*
ElectronVisitedLinkServiceFactory::GetInstance() {
  static base::NoDestructor<ElectronVisitedLinkServiceFactory> instance;
  return instance.get();
}

ElectronVisitedLinkServiceFactory::ElectronVisitedLinkServiceFactory()
    : BrowserContextKeyedServiceFactory(
          "ElectronVisitedLinkService",
          BrowserContextDependencyManager::GetInstance()) {}

ElectronVisitedLinkServiceFactory::~ElectronVisitedLinkServiceFactory() =
    default;

std::unique_ptr<KeyedService>
ElectronVisitedLinkServiceFactory::BuildServiceInstanceForBrowserContext(
    content::BrowserContext* context) const {
  return std::make_unique<ElectronVisitedLinkService>(context);
}

content::BrowserContext*
ElectronVisitedLinkServiceFactory::GetBrowserContextToUse(
    content::BrowserContext* context) const {
  return context && !context->IsOffTheRecord() ? context : nullptr;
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
      std::make_unique<ElectronHistoryClient>(), nullptr, nullptr, nullptr);
  service->Init(history::HistoryDatabaseParamsForPath(
      context->GetPath(), version_info::Channel::UNKNOWN));
  return service;
}

content::BrowserContext* ElectronHistoryServiceFactory::GetBrowserContextToUse(
    content::BrowserContext* context) const {
  return context && !context->IsOffTheRecord() ? context : nullptr;
}

}  // namespace electron::history_api
