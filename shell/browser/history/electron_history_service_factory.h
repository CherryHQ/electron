// Copyright (c) 2026 Cherry Studio.
// Use of this source code is governed by the MIT license that can be
// found in the LICENSE file.

#ifndef ELECTRON_SHELL_BROWSER_HISTORY_ELECTRON_HISTORY_SERVICE_FACTORY_H_
#define ELECTRON_SHELL_BROWSER_HISTORY_ELECTRON_HISTORY_SERVICE_FACTORY_H_

#include <memory>

#include "base/no_destructor.h"
#include "components/keyed_service/content/browser_context_keyed_service_factory.h"
#include "components/keyed_service/core/keyed_service.h"

class GURL;

namespace content {
class BrowserContext;
}

namespace history {
class HistoryService;
}

namespace visitedlink {
class PartitionedVisitedLinkWriter;
}

namespace electron::history_api {

bool CanAddHistoryUrl(const GURL& url);

class ElectronVisitedLinkService final : public KeyedService {
 public:
  explicit ElectronVisitedLinkService(content::BrowserContext* context);
  ~ElectronVisitedLinkService() override;

  ElectronVisitedLinkService(const ElectronVisitedLinkService&) = delete;
  ElectronVisitedLinkService& operator=(const ElectronVisitedLinkService&) =
      delete;

  visitedlink::PartitionedVisitedLinkWriter* writer() const {
    return writer_.get();
  }

 private:
  class Delegate;
  std::unique_ptr<Delegate> delegate_;
  std::unique_ptr<visitedlink::PartitionedVisitedLinkWriter> writer_;
};

class ElectronVisitedLinkServiceFactory final
    : public BrowserContextKeyedServiceFactory {
 public:
  static ElectronVisitedLinkService* GetForBrowserContext(
      content::BrowserContext* context,
      bool create);
  static ElectronVisitedLinkServiceFactory* GetInstance();

  ElectronVisitedLinkServiceFactory(const ElectronVisitedLinkServiceFactory&) =
      delete;
  ElectronVisitedLinkServiceFactory& operator=(
      const ElectronVisitedLinkServiceFactory&) = delete;

 private:
  friend class base::NoDestructor<ElectronVisitedLinkServiceFactory>;
  ElectronVisitedLinkServiceFactory();
  ~ElectronVisitedLinkServiceFactory() override;

  std::unique_ptr<KeyedService> BuildServiceInstanceForBrowserContext(
      content::BrowserContext* context) const override;
  content::BrowserContext* GetBrowserContextToUse(
      content::BrowserContext* context) const override;
};

class ElectronHistoryServiceFactory final
    : public BrowserContextKeyedServiceFactory {
 public:
  static history::HistoryService* GetForBrowserContext(
      content::BrowserContext* context,
      bool create);
  static ElectronHistoryServiceFactory* GetInstance();

  ElectronHistoryServiceFactory(const ElectronHistoryServiceFactory&) = delete;
  ElectronHistoryServiceFactory& operator=(
      const ElectronHistoryServiceFactory&) = delete;

 private:
  friend class base::NoDestructor<ElectronHistoryServiceFactory>;
  ElectronHistoryServiceFactory();
  ~ElectronHistoryServiceFactory() override;

  std::unique_ptr<KeyedService> BuildServiceInstanceForBrowserContext(
      content::BrowserContext* context) const override;
  content::BrowserContext* GetBrowserContextToUse(
      content::BrowserContext* context) const override;
};

}  // namespace electron::history_api

#endif  // ELECTRON_SHELL_BROWSER_HISTORY_ELECTRON_HISTORY_SERVICE_FACTORY_H_
