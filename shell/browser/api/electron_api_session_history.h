// Copyright (c) 2026 Cherry Studio.
// Use of this source code is governed by the MIT license that can be
// found in the LICENSE file.

#ifndef ELECTRON_SHELL_BROWSER_API_ELECTRON_API_SESSION_HISTORY_H_
#define ELECTRON_SHELL_BROWSER_API_ELECTRON_API_SESSION_HISTORY_H_

#include <string>

#include "base/memory/weak_ptr.h"
#include "base/scoped_observation.h"
#include "base/task/cancelable_task_tracker.h"
#include "components/history/core/browser/history_service.h"
#include "components/history/core/browser/history_service_observer.h"
#include "components/history/core/browser/history_types.h"
#include "gin/wrappable.h"
#include "shell/browser/event_emitter_mixin.h"
#include "v8/include/v8-local-handle.h"

class GURL;

namespace gin {
class Arguments;
class ObjectTemplateBuilder;
}  // namespace gin

namespace electron {
class ElectronBrowserContext;

namespace api {

class SessionHistory final : public gin::Wrappable<SessionHistory>,
                             public gin_helper::EventEmitterMixin<SessionHistory>,
                             private history::HistoryServiceObserver {
 public:
  static SessionHistory* Create(v8::Isolate* isolate,
                                ElectronBrowserContext* browser_context);

  explicit SessionHistory(ElectronBrowserContext* browser_context);
  ~SessionHistory() override;

  SessionHistory(const SessionHistory&) = delete;
  SessionHistory& operator=(const SessionHistory&) = delete;

  // gin::Wrappable
  static gin::WrapperInfo kWrapperInfo;
  static const char* GetClassName() { return "SessionHistory"; }
  gin::ObjectTemplateBuilder GetObjectTemplateBuilder(
      v8::Isolate* isolate) override;
  const gin::WrapperInfo* wrapper_info() const override;
  const char* GetHumanReadableName() const override;

  void Enable(gin::Arguments* args);
  v8::Local<v8::Promise> Query(v8::Isolate* isolate, gin::Arguments* args);
  v8::Local<v8::Promise> Autocomplete(v8::Isolate* isolate,
                                      const std::string& prefix,
                                      gin::Arguments* args);
  v8::Local<v8::Promise> GetVisits(v8::Isolate* isolate, const GURL& url);
  v8::Local<v8::Promise> AddUrl(v8::Isolate* isolate, gin::Arguments* args);
  v8::Local<v8::Promise> DeleteUrl(v8::Isolate* isolate, const GURL& url);
  v8::Local<v8::Promise> DeleteRange(v8::Isolate* isolate,
                                     double start_time_ms,
                                     double end_time_ms);
  v8::Local<v8::Promise> DeleteAll(v8::Isolate* isolate);

 private:
  history::HistoryService* EnsureHistoryService();

  // history::HistoryServiceObserver:
  void OnURLVisited(history::HistoryService* history_service,
                    const history::VisitedURLInfo& visited_url_info) override;
  void OnHistoryDeletions(history::HistoryService* history_service,
                          const history::DeletionInfo& deletion_info) override;
  void HistoryServiceBeingDeleted(
      history::HistoryService* history_service) override;

  base::WeakPtr<ElectronBrowserContext> browser_context_;
  base::CancelableTaskTracker task_tracker_;
  base::ScopedObservation<history::HistoryService,
                          history::HistoryServiceObserver>
      observation_{this};
};

}  // namespace api

}  // namespace electron

#endif  // ELECTRON_SHELL_BROWSER_API_ELECTRON_API_SESSION_HISTORY_H_
