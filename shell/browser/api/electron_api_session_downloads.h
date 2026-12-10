// Copyright (c) 2026 Cherry Studio.
// Use of this source code is governed by the MIT license that can be
// found in the LICENSE file.

#ifndef ELECTRON_SHELL_BROWSER_API_ELECTRON_API_SESSION_DOWNLOADS_H_
#define ELECTRON_SHELL_BROWSER_API_ELECTRON_API_SESSION_DOWNLOADS_H_

#include <cstdint>
#include <string>

#include "base/memory/weak_ptr.h"
#include "gin/wrappable.h"
#include "v8/include/v8-local-handle.h"

namespace download {
class DownloadItem;
}

namespace gin {
class ObjectTemplateBuilder;
}

namespace electron {
class ElectronBrowserContext;

namespace api {

void AttachDownloadMaxBytesLimit(download::DownloadItem* item,
                                 int64_t max_bytes);
bool ShouldBlockDownloadCompletionForMaxBytes(download::DownloadItem* item);
void MarkDownloadPrevented(download::DownloadItem* item);
bool IsDownloadPrevented(const download::DownloadItem* item);

class SessionDownloads final : public gin::Wrappable<SessionDownloads> {
 public:
  static SessionDownloads* Create(v8::Isolate* isolate,
                                  ElectronBrowserContext* browser_context);

  explicit SessionDownloads(ElectronBrowserContext* browser_context);
  ~SessionDownloads() override;

  SessionDownloads(const SessionDownloads&) = delete;
  SessionDownloads& operator=(const SessionDownloads&) = delete;

  // gin::Wrappable
  static gin::WrapperInfo kWrapperInfo;
  static const char* GetClassName() { return "SessionDownloads"; }
  gin::ObjectTemplateBuilder GetObjectTemplateBuilder(
      v8::Isolate* isolate) override;
  const gin::WrapperInfo* wrapper_info() const override;
  const char* GetHumanReadableName() const override;

  v8::Local<v8::Value> GetAll(v8::Isolate* isolate) const;
  v8::Local<v8::Value> GetByGuid(v8::Isolate* isolate,
                                 const std::string& guid) const;

 private:
  base::WeakPtr<ElectronBrowserContext> browser_context_;
};

}  // namespace api

}  // namespace electron

#endif  // ELECTRON_SHELL_BROWSER_API_ELECTRON_API_SESSION_DOWNLOADS_H_
