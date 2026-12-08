// Copyright (c) 2026 Cherry Studio.
// Use of this source code is governed by the MIT license that can be
// found in the LICENSE file.

#include "shell/browser/api/electron_api_session_downloads.h"

#include <algorithm>
#include <memory>
#include <vector>

#include "base/memory/raw_ptr.h"
#include "base/supports_user_data.h"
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

class DownloadMaxBytesEnforcer : public base::SupportsUserData::Data,
                                 private download::DownloadItem::Observer {
 public:
  DownloadMaxBytesEnforcer(download::DownloadItem* item, int64_t max_bytes)
      : item_(item), max_bytes_(max_bytes) {
    item_->AddObserver(this);
  }

  ~DownloadMaxBytesEnforcer() override {
    if (item_)
      item_->RemoveObserver(this);
  }

  void ClampMaxBytes(int64_t max_bytes) {
    if (max_bytes > 0 && (max_bytes_ <= 0 || max_bytes < max_bytes_))
      max_bytes_ = max_bytes;
  }

  void CheckLimit() {
    if (cancelling_ || !item_ || max_bytes_ <= 0)
      return;
    if (item_->GetReceivedBytes() > max_bytes_ ||
        (item_->GetTotalBytes() > 0 && item_->GetTotalBytes() > max_bytes_)) {
      cancelling_ = true;
      item_->Cancel(/*user_cancel=*/false);
    }
  }

 private:
  void OnDownloadUpdated(download::DownloadItem* item) override {
    if (item->GetState() != download::DownloadItem::IN_PROGRESS) {
      // Detach rather than calling RemoveUserData synchronously inside
      // OnDownloadUpdated to avoid re-entrant `delete this`.
      item->RemoveObserver(this);
      item_ = nullptr;
      return;
    }
    CheckLimit();
  }

  void OnDownloadDestroyed(download::DownloadItem* item) override {
    item->RemoveObserver(this);
    item_ = nullptr;
  }

  raw_ptr<download::DownloadItem> item_;
  int64_t max_bytes_;
  bool cancelling_ = false;
};

}  // namespace

void AttachDownloadMaxBytesLimit(download::DownloadItem* item,
                                 int64_t max_bytes) {
  if (!item || max_bytes <= 0)
    return;
  if (auto* existing = static_cast<DownloadMaxBytesEnforcer*>(
          item->GetUserData(kDownloadMaxBytesKey))) {
    existing->ClampMaxBytes(max_bytes);
    existing->CheckLimit();
    return;
  }
  auto enforcer = std::make_unique<DownloadMaxBytesEnforcer>(item, max_bytes);
  auto* raw_enforcer = enforcer.get();
  item->SetUserData(kDownloadMaxBytesKey, std::move(enforcer));
  raw_enforcer->CheckLimit();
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
