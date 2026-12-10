// Copyright (c) 2015 GitHub, Inc.
// Use of this source code is governed by the MIT license that can be
// found in the LICENSE file.

#ifndef ELECTRON_SHELL_BROWSER_ELECTRON_DOWNLOAD_MANAGER_DELEGATE_H_
#define ELECTRON_SHELL_BROWSER_ELECTRON_DOWNLOAD_MANAGER_DELEGATE_H_

#include <cstdint>
#include <optional>
#include <string>

#include "base/containers/flat_map.h"
#include "base/files/file_path.h"
#include "base/memory/raw_ptr.h"
#include "base/memory/weak_ptr.h"
#include "components/download/public/common/download_item.h"
#include "content/public/browser/download_manager_delegate.h"
#include "shell/browser/ui/file_dialog.h"
#include "shell/common/gin_converters/browser_apis_converter.h"

namespace content {
class DownloadManager;
}

namespace gin_helper {
class Dictionary;
}

namespace electron {

class ElectronDownloadManagerDelegate
    : public content::DownloadManagerDelegate {
 public:
  explicit ElectronDownloadManagerDelegate(content::DownloadManager* manager);
  ~ElectronDownloadManagerDelegate() override;

  // disable copy
  ElectronDownloadManagerDelegate(const ElectronDownloadManagerDelegate&) =
      delete;
  ElectronDownloadManagerDelegate& operator=(
      const ElectronDownloadManagerDelegate&) = delete;

  struct PendingDownloadOptions {
    base::FilePath save_path;
    int64_t max_bytes = 0;
    bool prompt = false;
  };

  void RegisterPendingDownloadOptions(const std::string& guid,
                                      PendingDownloadOptions options);
  void ClearPendingDownloadOptions(const std::string& guid);

  // content::DownloadManagerDelegate:
  void Shutdown() override;
  bool DetermineDownloadTarget(
      download::DownloadItem* download,
      download::DownloadTargetCallback* callback) override;
  bool ShouldCompleteDownload(download::DownloadItem* item,
                              base::OnceClosure complete_callback) override;
  bool ShouldOpenDownload(
      download::DownloadItem* download,
      content::DownloadOpenDelayedCallback callback) override;
  void GetNextId(content::DownloadIdCallback callback) override;

 private:
  struct ExplicitTargetCandidate {
    base::FilePath save_path;
    bool update_api_save_path = false;
    bool validate_safe_path = false;
    download::DownloadItem::TargetDisposition target_disposition =
        download::DownloadItem::TARGET_DISPOSITION_OVERWRITE;
  };

  // Get the save path set on the associated api::DownloadItem object
  void GetItemSavePath(download::DownloadItem* item, base::FilePath* path);
  void GetItemSaveDialogOptions(download::DownloadItem* item,
                                file_dialog::DialogSettings* options);

  bool MaybeInvokeDownloadPolicyHandler(
      download::DownloadItem* item,
      const base::FilePath& default_path,
      ExplicitTargetCandidate explicit_target,
      download::DownloadTargetCallback* callback);

  void OnDownloadPathGenerated(const std::string& download_guid,
                               download::DownloadTargetCallback callback,
                               bool prompt,
                               const base::FilePath& default_path);

  void OnDownloadSaveDialogDone(
      const std::string& download_guid,
      download::DownloadTargetCallback download_callback,
      gin_helper::Dictionary result);

  void OnDownloadPolicyDecision(
      const std::string& download_guid,
      const base::FilePath& default_path,
      ExplicitTargetCandidate explicit_target,
      download::DownloadTargetCallback download_callback,
      std::optional<browser_apis::DownloadPolicyDecision> decision);

  void ShowSaveDialogForDownload(const std::string& download_guid,
                                 const base::FilePath& default_path,
                                 download::DownloadTargetCallback callback);

  base::FilePath last_saved_directory_;

  base::flat_map<std::string, PendingDownloadOptions> pending_options_;

  raw_ptr<content::DownloadManager> download_manager_;
  base::WeakPtrFactory<ElectronDownloadManagerDelegate> weak_ptr_factory_{this};
};

}  // namespace electron

#endif  // ELECTRON_SHELL_BROWSER_ELECTRON_DOWNLOAD_MANAGER_DELEGATE_H_
