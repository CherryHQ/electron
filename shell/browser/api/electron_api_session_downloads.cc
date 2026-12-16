// Copyright (c) 2026 Cherry Studio.
// Use of this source code is governed by the MIT license that can be
// found in the LICENSE file.

#include "shell/browser/api/electron_api_session_downloads.h"

#include <algorithm>
#include <memory>
#include <vector>

#include "base/functional/bind.h"
#include "base/memory/raw_ptr.h"
#include "base/memory/weak_ptr.h"
#include "base/scoped_observation.h"
#include "base/supports_user_data.h"
#include "base/task/sequenced_task_runner.h"
#include "components/download/public/common/download_item.h"
#include "content/public/browser/download_manager.h"
#include "gin/object_template_builder.h"
#include "shell/browser/api/electron_api_download_item.h"
#include "shell/browser/electron_browser_context.h"
#include "shell/common/gin_converters/std_converter.h"
#include "shell/common/gin_helper/wrappable_pointer_tags.h"
#include "v8/include/cppgc/allocation.h"
#include "v8/include/v8-container.h"
#include "v8/include/v8-cppgc.h"
#include "v8/include/v8-local-handle.h"
#include "v8/include/v8-primitive.h"

namespace electron::api {

namespace {

const void* kDownloadMaxBytesKey = &kDownloadMaxBytesKey;
const void* kDownloadPreventedKey = &kDownloadPreventedKey;

struct PreventedDownloadMarker : base::SupportsUserData::Data {};

class DownloadMaxBytesEnforcer : public base::SupportsUserData::Data,
                                 private download::DownloadItem::Observer {
 public:
  DownloadMaxBytesEnforcer(download::DownloadItem* item, int64_t max_bytes)
      : item_(item), max_bytes_(max_bytes) {
    observation_.Observe(item);
  }

  ~DownloadMaxBytesEnforcer() override = default;

  void EnsureObserving(download::DownloadItem* item) {
    if (!item || item->GetState() == download::DownloadItem::COMPLETE ||
        item->GetState() == download::DownloadItem::CANCELLED) {
      return;
    }
    item_ = item;
    if (!observation_.IsObservingSource(item))
      observation_.Observe(item);
  }

  bool ShouldBlockCompletion(download::DownloadItem* item) {
    if (!item || max_bytes_ <= 0)
      return false;
    item_ = item;
    if (cancelling_)
      return true;
    if (item->GetReceivedBytes() > max_bytes_ ||
        (item->GetTotalBytes() > 0 && item->GetTotalBytes() > max_bytes_)) {
      CheckLimit(/*in_observer=*/true);
      return true;
    }
    return false;
  }

  void ClampMaxBytes(int64_t max_bytes) {
    if (max_bytes > 0 && (max_bytes_ <= 0 || max_bytes < max_bytes_))
      max_bytes_ = max_bytes;
  }

  void CheckLimit(bool in_observer = false) {
    if (cancelling_ || !item_ || max_bytes_ <= 0)
      return;
    if (item_->GetReceivedBytes() > max_bytes_ ||
        (item_->GetTotalBytes() > 0 && item_->GetTotalBytes() > max_bytes_)) {
      cancelling_ = true;
      if (in_observer) {
        base::SequencedTaskRunner::GetCurrentDefault()->PostTask(
            FROM_HERE, base::BindOnce(&DownloadMaxBytesEnforcer::CancelNow,
                                      weak_factory_.GetWeakPtr()));
        return;
      }
      item_->Cancel(/*user_cancel=*/false);
    }
  }

 private:
  void CancelNow() {
    if (!item_)
      return;
    const auto state = item_->GetState();
    if (state == download::DownloadItem::COMPLETE ||
        state == download::DownloadItem::CANCELLED) {
      return;
    }
    item_->Cancel(/*user_cancel=*/false);
  }

  void OnDownloadUpdated(download::DownloadItem* item) override {
    const auto state = item->GetState();
    if (state == download::DownloadItem::COMPLETE ||
        state == download::DownloadItem::CANCELLED) {
      // Detach rather than calling RemoveUserData synchronously inside
      // OnDownloadUpdated to avoid re-entrant `delete this`.
      weak_factory_.InvalidateWeakPtrs();
      observation_.Reset();
      item_ = nullptr;
      return;
    }
    if (state == download::DownloadItem::INTERRUPTED) {
      cancelling_ = false;
      weak_factory_.InvalidateWeakPtrs();
      return;
    }
    CheckLimit(/*in_observer=*/true);
  }

  void OnDownloadDestroyed(download::DownloadItem* item) override {
    weak_factory_.InvalidateWeakPtrs();
    observation_.Reset();
    item_ = nullptr;
  }

  raw_ptr<download::DownloadItem> item_;
  base::ScopedObservation<download::DownloadItem,
                          download::DownloadItem::Observer>
      observation_{this};
  int64_t max_bytes_;
  bool cancelling_ = false;
  base::WeakPtrFactory<DownloadMaxBytesEnforcer> weak_factory_{this};
};

}  // namespace

void AttachDownloadMaxBytesLimit(download::DownloadItem* item,
                                 int64_t max_bytes) {
  if (!item || max_bytes <= 0)
    return;
  if (auto* existing = static_cast<DownloadMaxBytesEnforcer*>(
          item->GetUserData(kDownloadMaxBytesKey))) {
    existing->EnsureObserving(item);
    existing->ClampMaxBytes(max_bytes);
    existing->CheckLimit();
    return;
  }
  auto enforcer = std::make_unique<DownloadMaxBytesEnforcer>(item, max_bytes);
  auto* raw_enforcer = enforcer.get();
  item->SetUserData(kDownloadMaxBytesKey, std::move(enforcer));
  raw_enforcer->CheckLimit();
}

bool ShouldBlockDownloadCompletionForMaxBytes(download::DownloadItem* item) {
  if (!item)
    return false;
  auto* existing = static_cast<DownloadMaxBytesEnforcer*>(
      item->GetUserData(kDownloadMaxBytesKey));
  return existing && existing->ShouldBlockCompletion(item);
}

void MarkDownloadPrevented(download::DownloadItem* item) {
  if (item) {
    item->SetUserData(kDownloadPreventedKey,
                      std::make_unique<PreventedDownloadMarker>());
  }
}

bool IsDownloadPrevented(const download::DownloadItem* item) {
  return item && item->GetUserData(kDownloadPreventedKey) != nullptr;
}

gin::WrapperInfo SessionDownloads::kWrapperInfo =
    electron::MakeWrapperInfo(electron::kElectronSessionDownloads);

// static
SessionDownloads* SessionDownloads::Create(
    v8::Isolate* isolate,
    ElectronBrowserContext* browser_context) {
  return cppgc::MakeGarbageCollected<SessionDownloads>(
      isolate->GetCppHeap()->GetAllocationHandle(), browser_context);
}

SessionDownloads::SessionDownloads(ElectronBrowserContext* browser_context)
    : browser_context_(browser_context ? browser_context->GetWeakPtr()
                                       : nullptr) {}

SessionDownloads::~SessionDownloads() = default;

gin::ObjectTemplateBuilder SessionDownloads::GetObjectTemplateBuilder(
    v8::Isolate* isolate) {
  return gin::Wrappable<SessionDownloads>::GetObjectTemplateBuilder(isolate)
      .SetMethod("getAll", &SessionDownloads::GetAll)
      .SetMethod("getByGuid", &SessionDownloads::GetByGuid);
}

const gin::WrapperInfo* SessionDownloads::wrapper_info() const {
  return &kWrapperInfo;
}

const char* SessionDownloads::GetHumanReadableName() const {
  return "Electron / SessionDownloads";
}

v8::Local<v8::Value> SessionDownloads::GetAll(v8::Isolate* isolate) const {
  v8::LocalVector<v8::Value> v8_items(isolate);
  if (browser_context_) {
    if (auto* manager = browser_context_->GetDownloadManager()) {
      content::DownloadManager::DownloadVector downloads;
      manager->GetAllDownloads(&downloads);
      v8_items.reserve(downloads.size());
      for (download::DownloadItem* item : downloads) {
        if (item->IsSavePackageDownload() || IsDownloadPrevented(item))
          continue;
        if (auto* api_item = DownloadItem::FromOrCreate(isolate, item)) {
          v8::Local<v8::Value> v8_item;
          if (gin::TryConvertToV8(isolate, api_item, &v8_item))
            v8_items.push_back(v8_item);
        }
      }
    }
  }
  return v8::Array::New(isolate, v8_items.data(), v8_items.size());
}

v8::Local<v8::Value> SessionDownloads::GetByGuid(
    v8::Isolate* isolate,
    const std::string& guid) const {
  if (browser_context_) {
    if (auto* manager = browser_context_->GetDownloadManager()) {
      if (download::DownloadItem* item = manager->GetDownloadByGuid(guid)) {
        if (item->IsSavePackageDownload() || IsDownloadPrevented(item))
          return v8::Null(isolate);
        if (auto* api_item = DownloadItem::FromOrCreate(isolate, item)) {
          v8::Local<v8::Value> out;
          if (gin::TryConvertToV8(isolate, api_item, &out))
            return out;
        }
      }
    }
  }
  return v8::Null(isolate);
}

}  // namespace electron::api
