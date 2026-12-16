// Copyright (c) 2015 GitHub, Inc.
// Use of this source code is governed by the MIT license that can be
// found in the LICENSE file.

#include "shell/browser/electron_download_manager_delegate.h"

#include <string>
#include <string_view>
#include <utility>

#include "base/files/file_util.h"
#include "base/functional/bind.h"
#include "base/logging.h"
#include "base/strings/utf_string_conversions.h"
#include "base/task/thread_pool.h"
#include "base/threading/thread_restrictions.h"
#include "chrome/common/pref_names.h"
#include "components/download/public/common/download_danger_type.h"
#include "components/prefs/pref_service.h"
#include "content/public/browser/browser_context.h"
#include "content/public/browser/browser_thread.h"
#include "content/public/browser/download_item_utils.h"
#include "content/public/browser/download_manager.h"
#include "electron/buildflags/buildflags.h"
#include "net/base/filename_util.h"
#include "shell/browser/api/electron_api_download_item.h"
#include "shell/browser/api/electron_api_session_downloads.h"
#include "shell/browser/api/electron_api_web_contents.h"
#include "shell/browser/electron_browser_context.h"
#include "shell/browser/javascript_environment.h"
#include "shell/browser/native_window.h"
#include "shell/browser/ui/file_dialog.h"
#include "shell/browser/web_contents_preferences.h"
#include "shell/common/gin_converters/callback_converter.h"
#include "shell/common/gin_converters/file_path_converter.h"
#include "shell/common/gin_helper/dictionary.h"
#include "shell/common/gin_helper/promise.h"
#include "shell/common/thread_restrictions.h"

#if BUILDFLAG(IS_WIN)
#include <vector>

#include "base/i18n/case_conversion.h"
#include "base/win/registry.h"
#include "ui/base/l10n/l10n_util.h"
#include "ui/shell_dialogs/execute_select_file_win.h"
#include "ui/strings/grit/ui_strings.h"
#endif  // BUILDFLAG(IS_WIN)

namespace electron {

namespace {

// Reject relative/directory/root paths and symlink targets before writing.
bool IsSafeDownloadSavePath(const base::FilePath& path) {
  if (!browser_apis::IsValidAbsoluteSavePath(path))
    return false;
  ScopedAllowBlockingForElectron allow_blocking;
  return !base::IsLink(path) && !base::DirectoryExists(path);
}

bool IsDownloadStopped(download::DownloadItem* item) {
  return !item || item->IsDone() ||
         api::ShouldBlockDownloadCompletionForMaxBytes(item);
}

base::FilePath MakeIntermediateDownloadPath(const base::FilePath& save_path) {
  return save_path.AddExtensionASCII(".crdownload");
}

void CompleteDownloadTarget(
    download::DownloadItem* item,
    const base::FilePath& target_path,
    bool use_intermediate_path,
    bool update_api_save_path,
    download::DownloadItem::TargetDisposition disposition,
    download::DownloadTargetCallback callback) {
  if (update_api_save_path) {
    if (auto* api_download = api::DownloadItem::FromDownloadItem(item))
      api_download->SetSavePath(target_path);
  }
  const bool can_use_intermediate =
      use_intermediate_path &&
      browser_apis::IsValidAbsoluteSavePath(target_path);
  download::DownloadTargetInfo target_info;
  target_info.target_path = target_path;
  target_info.intermediate_path =
      can_use_intermediate ? MakeIntermediateDownloadPath(target_path)
                           : target_path;
  target_info.target_disposition = disposition;
  target_info.insecure_download_status = item->GetInsecureDownloadStatus();
  std::move(callback).Run(std::move(target_info));
}

void CancelDownloadTarget(download::DownloadItem* item,
                          bool cancel_item,
                          download::DownloadTargetCallback callback) {
  if (cancel_item && item)
    item->Cancel(/*user_cancel=*/false);
  download::DownloadTargetInfo canceled;
  canceled.interrupt_reason = download::DOWNLOAD_INTERRUPT_REASON_USER_CANCELED;
  if (item)
    canceled.insecure_download_status = item->GetInsecureDownloadStatus();
  std::move(callback).Run(std::move(canceled));
}

// Generate default file path to save the download.
base::FilePath CreateDownloadPath(const GURL& url,
                                  const std::string& content_disposition,
                                  const std::string& suggested_filename,
                                  const std::string& mime_type,
                                  const base::FilePath& last_saved_directory,
                                  const base::FilePath& default_download_path) {
  auto generated_name =
      net::GenerateFileName(url, content_disposition, std::string(),
                            suggested_filename, mime_type, "download");

  base::FilePath download_path;

  // If the last saved directory is a non-empty existent path, use it as the
  // default.
  if (last_saved_directory.empty() || !base::PathExists(last_saved_directory)) {
    download_path = default_download_path;

    if (!base::PathExists(download_path))
      base::CreateDirectory(download_path);
  } else {
    // Otherwise use the global default.
    download_path = last_saved_directory;
  }

  return download_path.Append(generated_name);
}

#if BUILDFLAG(IS_WIN)
// Get the file type description from the registry. This will be "Text Document"
// for .txt files, "JPEG Image" for .jpg files, etc. If the registry doesn't
// have an entry for the file type, we return false, true if the description was
// found. 'file_ext' must be in form ".txt".
// Modified from ui/shell_dialogs/select_file_dialog_win.cc
bool GetRegistryDescriptionFromExtension(const std::string& file_ext,
                                         std::string* reg_description) {
  DCHECK(reg_description);
  base::win::RegKey reg_ext(HKEY_CLASSES_ROOT,
                            base::UTF8ToWide(file_ext).c_str(), KEY_READ);
  std::wstring reg_app;
  if (reg_ext.ReadValue(nullptr, &reg_app) == ERROR_SUCCESS &&
      !reg_app.empty()) {
    base::win::RegKey reg_link(HKEY_CLASSES_ROOT, reg_app.c_str(), KEY_READ);
    std::wstring description;
    if (reg_link.ReadValue(nullptr, &description) == ERROR_SUCCESS) {
      *reg_description = base::WideToUTF8(description);
      return true;
    }
  }
  return false;
}

// Set up a filter for a Save/Open dialog, |ext_desc| as the text descriptions
// of the |file_ext| types (optional), and (optionally) the default 'All Files'
// view. The purpose of the filter is to show only files of a particular type in
// a Windows Save/Open dialog box. The resulting filter is returned. The filters
// created here are:
//   1. only files that have 'file_ext' as their extension
//   2. all files (only added if 'include_all_files' is true)
// If a description is not provided for a file extension, it will be retrieved
// from the registry. If the file extension does not exist in the registry, a
// default description will be created (e.g. "qqq" yields "QQQ File").
// Modified from ui/shell_dialogs/select_file_dialog_win.cc
file_dialog::Filters FormatFilterForExtensions(
    const std::vector<std::string>& file_ext,
    const std::vector<std::string>& ext_desc,
    bool include_all_files,
    bool keep_extension_visible) {
  const std::string all_ext = "*";
  const std::string all_desc =
      l10n_util::GetStringUTF8(IDS_APP_SAVEAS_ALL_FILES);

  DCHECK(file_ext.size() >= ext_desc.size());

  if (file_ext.empty())
    include_all_files = true;

  file_dialog::Filters result;
  result.reserve(file_ext.size() + 1);

  for (size_t i = 0; i < file_ext.size(); ++i) {
    std::string ext = file_ext[i];
    std::string desc;
    if (i < ext_desc.size())
      desc = ext_desc[i];

    if (ext.empty()) {
      // Force something reasonable to appear in the dialog box if there is no
      // extension provided.
      include_all_files = true;
      continue;
    }

    if (desc.empty()) {
      DCHECK(ext.find('.') != std::string::npos);
      std::string first_extension = ext.substr(ext.find('.'));
      size_t first_separator_index = first_extension.find(';');
      if (first_separator_index != std::string::npos)
        first_extension = first_extension.substr(0, first_separator_index);

      // Find the extension name without the preceding '.' character.
      std::string ext_name = first_extension;
      size_t ext_index = ext_name.find_first_not_of('.');
      if (ext_index != std::string::npos)
        ext_name = ext_name.substr(ext_index);

      if (!GetRegistryDescriptionFromExtension(first_extension, &desc)) {
        // The extension doesn't exist in the registry. Create a description
        // based on the unknown extension type (i.e. if the extension is .qqq,
        // then we create a description "QQQ File").
        desc = l10n_util::GetStringFUTF8(
            IDS_APP_SAVEAS_EXTENSION_FORMAT,
            base::i18n::ToUpper(base::UTF8ToUTF16(ext_name)));
        include_all_files = true;
      }
      if (desc.empty())
        desc = "*." + ext_name;
    } else if (keep_extension_visible) {
      // Having '*' in the description could cause the windows file dialog to
      // not include the file extension in the file dialog. So strip out any '*'
      // characters if `keep_extension_visible` is set.
      base::ReplaceChars(desc, "*", std::string_view(), &desc);
    }

    // Remove the preceding '.' character from the extension.
    size_t ext_index = ext.find_first_not_of('.');
    if (ext_index != std::string::npos)
      ext = ext.substr(ext_index);
    result.push_back({desc, {ext}});
  }

  if (include_all_files)
    result.push_back({all_desc, {all_ext}});

  return result;
}
#endif  // BUILDFLAG(IS_WIN)

}  // namespace

ElectronDownloadManagerDelegate::ElectronDownloadManagerDelegate(
    content::DownloadManager* manager)
    : download_manager_(manager) {}

ElectronDownloadManagerDelegate::~ElectronDownloadManagerDelegate() {
  if (download_manager_) {
    DCHECK_EQ(static_cast<content::DownloadManagerDelegate*>(this),
              download_manager_->GetDelegate());
    download_manager_->SetDelegate(nullptr);
    download_manager_ = nullptr;
  }
}

void ElectronDownloadManagerDelegate::GetItemSavePath(
    download::DownloadItem* item,
    base::FilePath* path) {
  api::DownloadItem* download = api::DownloadItem::FromDownloadItem(item);
  if (download)
    *path = download->GetSavePath();
}

void ElectronDownloadManagerDelegate::GetItemSaveDialogOptions(
    download::DownloadItem* item,
    file_dialog::DialogSettings* options) {
  api::DownloadItem* download = api::DownloadItem::FromDownloadItem(item);
  if (download)
    *options = download->GetSaveDialogOptions();
}

void ElectronDownloadManagerDelegate::RegisterPendingDownloadOptions(
    const std::string& guid,
    PendingDownloadOptions options) {
  if (guid.empty())
    return;
  if (pending_options_.size() >= 1024)
    pending_options_.clear();
  pending_options_[guid] = std::move(options);
}

void ElectronDownloadManagerDelegate::ClearPendingDownloadOptions(
    const std::string& guid) {
  pending_options_.erase(guid);
}

bool ElectronDownloadManagerDelegate::MaybeInvokeDownloadPolicyHandler(
    download::DownloadItem* item,
    const base::FilePath& default_path,
    ExplicitTargetCandidate explicit_target,
    download::DownloadTargetCallback* callback) {
#if BUILDFLAG(ENABLE_CHERRY_BROWSER_APIS)
  auto* browser_context = static_cast<ElectronBrowserContext*>(
      download_manager_->GetBrowserContext());
  auto handler = browser_context ? browser_context->GetDownloadPolicyHandler()
                                 : DownloadPolicyHandler();
  if (!handler)
    return false;

  content::WebContents* web_contents =
      content::DownloadItemUtils::GetWebContents(item);
  browser_apis::DownloadPolicyDetails details;
  details.guid = item->GetGuid();
  details.url = item->GetURL();
  details.url_chain = item->GetUrlChain();
  details.suggested_filename = base::UTF16ToUTF8(
      net::GenerateFileName(item->GetURL(), item->GetContentDisposition(),
                            std::string(), item->GetSuggestedFilename(),
                            item->GetMimeType(), "download")
          .LossyDisplayName());
  details.mime_type = item->GetMimeType();
  details.total_bytes = item->GetTotalBytes();
  if (auto* api_wc = api::WebContents::From(web_contents))
    details.web_contents_id = api_wc->ID();
  details.danger_type = item->GetDangerType();
  details.insecure_status = item->GetInsecureDownloadStatus();

  handler.Run(details,
              base::BindOnce(
                  &ElectronDownloadManagerDelegate::OnDownloadPolicyDecision,
                  weak_ptr_factory_.GetWeakPtr(), item->GetGuid(), default_path,
                  std::move(explicit_target), std::move(*callback)));
  return true;
#else
  return false;
#endif
}

void ElectronDownloadManagerDelegate::OnDownloadPathGenerated(
    const std::string& download_guid,
    download::DownloadTargetCallback callback,
    bool prompt,
    const base::FilePath& default_path) {
  DCHECK_CURRENTLY_ON(content::BrowserThread::UI);
  ScopedAllowBlockingForElectron allow_blocking;

  auto* item = download_manager_->GetDownloadByGuid(download_guid);
  if (IsDownloadStopped(item)) {
    CancelDownloadTarget(item, /*cancel_item=*/false, std::move(callback));
    return;
  }

  base::FilePath path;
  GetItemSavePath(item, &path);
  ExplicitTargetCandidate explicit_target;
  explicit_target.save_path = path;
  explicit_target.target_disposition =
      download::DownloadItem::TARGET_DISPOSITION_PROMPT;
  if (MaybeInvokeDownloadPolicyHandler(item, default_path,
                                       std::move(explicit_target), &callback)) {
    return;
  }

  // Show save dialog if save path was not set already on item
  if (path.empty()) {
    if (prompt || default_path.empty()) {
      ShowSaveDialogForDownload(download_guid, default_path,
                                std::move(callback));
    } else {
      CompleteDownloadTarget(
          item, default_path, /*use_intermediate_path=*/true,
          /*update_api_save_path=*/true,
          download::DownloadItem::TARGET_DISPOSITION_OVERWRITE,
          std::move(callback));
    }
  } else {
    CompleteDownloadTarget(item, path, /*use_intermediate_path=*/false,
                           /*update_api_save_path=*/false,
                           download::DownloadItem::TARGET_DISPOSITION_PROMPT,
                           std::move(callback));
  }
}

void ElectronDownloadManagerDelegate::ShowSaveDialogForDownload(
    const std::string& download_guid,
    const base::FilePath& default_path,
    download::DownloadTargetCallback callback) {
  DCHECK_CURRENTLY_ON(content::BrowserThread::UI);
  ScopedAllowBlockingForElectron allow_blocking;

  auto* item = download_manager_->GetDownloadByGuid(download_guid);
  if (IsDownloadStopped(item)) {
    CancelDownloadTarget(item, /*cancel_item=*/false, std::move(callback));
    return;
  }

  NativeWindow* window = nullptr;
  content::WebContents* web_contents =
      content::DownloadItemUtils::GetWebContents(item);
  if (auto* relay = web_contents
                        ? NativeWindowRelay::FromWebContents(web_contents)
                        : nullptr)
    window = relay->GetNativeWindow();

  file_dialog::DialogSettings settings;
  GetItemSaveDialogOptions(item, &settings);

  if (!settings.parent_window)
    settings.parent_window = window;
  if (settings.title.empty())
    settings.title = item->GetURL().spec();
  if (settings.default_path.empty())
    settings.default_path = default_path;

  auto* web_preferences = WebContentsPreferences::From(web_contents);
  const bool offscreen = !web_preferences || web_preferences->IsOffscreen();
  settings.force_detached = offscreen;

#if BUILDFLAG(IS_WIN)
  if (settings.filters.empty()) {
    const std::wstring extension = settings.default_path.FinalExtension();
    if (!extension.empty()) {
      settings.filters = FormatFilterForExtensions(
          {base::WideToUTF8(extension)}, {""}, true, true);
    }
  }
#endif  // BUILDFLAG(IS_WIN)

  v8::Isolate* isolate = JavascriptEnvironment::GetIsolate();
  v8::HandleScope scope(isolate);
  gin_helper::Promise<gin_helper::Dictionary> dialog_promise(isolate);
  auto dialog_callback = base::BindOnce(
      &ElectronDownloadManagerDelegate::OnDownloadSaveDialogDone,
      weak_ptr_factory_.GetWeakPtr(), download_guid, std::move(callback));

  std::ignore = dialog_promise.Then(std::move(dialog_callback));
  file_dialog::ShowSaveDialog(settings, std::move(dialog_promise));
}

void ElectronDownloadManagerDelegate::OnDownloadPolicyDecision(
    const std::string& download_guid,
    const base::FilePath& default_path,
    ExplicitTargetCandidate explicit_target,
    download::DownloadTargetCallback download_callback,
    std::optional<browser_apis::DownloadPolicyDecision> decision) {
  DCHECK_CURRENTLY_ON(content::BrowserThread::UI);
  auto* item = download_manager_
                   ? download_manager_->GetDownloadByGuid(download_guid)
                   : nullptr;
  if (IsDownloadStopped(item)) {
    CancelDownloadTarget(item, /*cancel_item=*/false,
                         std::move(download_callback));
    return;
  }

  if (decision && decision->action == "prompt") {
    if (decision->max_bytes && *decision->max_bytes > 0) {
      api::AttachDownloadMaxBytesLimit(item, *decision->max_bytes);
      if (IsDownloadStopped(item)) {
        CancelDownloadTarget(item, /*cancel_item=*/false,
                             std::move(download_callback));
        return;
      }
    }
    base::FilePath fallback_default = explicit_target.save_path.empty()
                                          ? default_path
                                          : explicit_target.save_path;
    ShowSaveDialogForDownload(download_guid,
                              decision->default_path.value_or(fallback_default),
                              std::move(download_callback));
    return;
  }

  if (decision && decision->action == "allow") {
    if (decision->save_path) {
      if (IsSafeDownloadSavePath(*decision->save_path)) {
        if (decision->max_bytes && *decision->max_bytes > 0) {
          api::AttachDownloadMaxBytesLimit(item, *decision->max_bytes);
          if (IsDownloadStopped(item)) {
            CancelDownloadTarget(item, /*cancel_item=*/false,
                                 std::move(download_callback));
            return;
          }
        }
        CompleteDownloadTarget(
            item, *decision->save_path, /*use_intermediate_path=*/true,
            /*update_api_save_path=*/true,
            download::DownloadItem::TARGET_DISPOSITION_OVERWRITE,
            std::move(download_callback));
        return;
      }
    } else if (!explicit_target.save_path.empty() &&
               (!explicit_target.validate_safe_path ||
                IsSafeDownloadSavePath(explicit_target.save_path))) {
      if (decision->max_bytes && *decision->max_bytes > 0) {
        api::AttachDownloadMaxBytesLimit(item, *decision->max_bytes);
        if (IsDownloadStopped(item)) {
          CancelDownloadTarget(item, /*cancel_item=*/false,
                               std::move(download_callback));
          return;
        }
      }
      CompleteDownloadTarget(
          item, explicit_target.save_path,
          /*use_intermediate_path=*/true, explicit_target.update_api_save_path,
          explicit_target.target_disposition, std::move(download_callback));
      return;
    } else if (explicit_target.save_path.empty() && !default_path.empty()) {
      if (decision->max_bytes && *decision->max_bytes > 0) {
        api::AttachDownloadMaxBytesLimit(item, *decision->max_bytes);
        if (IsDownloadStopped(item)) {
          CancelDownloadTarget(item, /*cancel_item=*/false,
                               std::move(download_callback));
          return;
        }
      }
      CompleteDownloadTarget(
          item, default_path, /*use_intermediate_path=*/true,
          /*update_api_save_path=*/true,
          download::DownloadItem::TARGET_DISPOSITION_OVERWRITE,
          std::move(download_callback));
      return;
    }
  }

  if (decision && decision->reason) {
    DVLOG(1) << "Download cancelled by policy handler: " << *decision->reason;
  }
  CancelDownloadTarget(item, /*cancel_item=*/true,
                       std::move(download_callback));
}

void ElectronDownloadManagerDelegate::OnDownloadSaveDialogDone(
    const std::string& download_guid,
    download::DownloadTargetCallback download_callback,
    gin_helper::Dictionary result) {
  DCHECK_CURRENTLY_ON(content::BrowserThread::UI);

  auto* item = download_manager_->GetDownloadByGuid(download_guid);
  if (IsDownloadStopped(item)) {
    CancelDownloadTarget(item, /*cancel_item=*/false,
                         std::move(download_callback));
    return;
  }

  const bool canceled = result.ValueOrDefault("canceled", true);

  base::FilePath path;

  if (!canceled) {
    if (result.Get("filePath", &path)) {
      // Remember the last selected download directory.
      last_saved_directory_ = path.DirName();

      api::DownloadItem* download = api::DownloadItem::FromDownloadItem(item);
      if (download)
        download->SetSavePath(path);
    }
  }

  // Running the DownloadTargetCallback with an empty FilePath signals that the
  // download should be cancelled. If user cancels the file save dialog, run
  // the callback with empty FilePath.
  const auto interrupt_reason =
      path.empty() ? download::DOWNLOAD_INTERRUPT_REASON_USER_CANCELED
                   : download::DOWNLOAD_INTERRUPT_REASON_NONE;
  download::DownloadTargetInfo target_info;
  target_info.target_path = path;
  target_info.intermediate_path = std::move(path);
  target_info.target_disposition =
      download::DownloadItem::TARGET_DISPOSITION_PROMPT;
  target_info.insecure_download_status = item->GetInsecureDownloadStatus();
  target_info.interrupt_reason = interrupt_reason;
  std::move(download_callback).Run(std::move(target_info));
}

void ElectronDownloadManagerDelegate::Shutdown() {
  pending_options_.clear();
  weak_ptr_factory_.InvalidateWeakPtrs();
  download_manager_ = nullptr;
}

bool ElectronDownloadManagerDelegate::DetermineDownloadTarget(
    download::DownloadItem* download,
    download::DownloadTargetCallback* callback) {
  DCHECK_CURRENTLY_ON(content::BrowserThread::UI);

  std::optional<PendingDownloadOptions> pending;
  if (auto it = pending_options_.find(download->GetGuid());
      it != pending_options_.end()) {
    pending = std::move(it->second);
    pending_options_.erase(it);
  }

  if (IsDownloadStopped(download)) {
    CancelDownloadTarget(download, /*cancel_item=*/false, std::move(*callback));
    return true;
  }

  if (pending && pending->max_bytes > 0) {
    api::AttachDownloadMaxBytesLimit(download, pending->max_bytes);
    if (IsDownloadStopped(download)) {
      CancelDownloadTarget(download, /*cancel_item=*/false,
                           std::move(*callback));
      return true;
    }
  }

  if (pending && !pending->save_path.empty()) {
    if (!IsSafeDownloadSavePath(pending->save_path)) {
      CancelDownloadTarget(download, /*cancel_item=*/true,
                           std::move(*callback));
      return true;
    }
    ExplicitTargetCandidate explicit_target;
    explicit_target.save_path = pending->save_path;
    explicit_target.update_api_save_path = true;
    explicit_target.validate_safe_path = true;
    if (MaybeInvokeDownloadPolicyHandler(download, pending->save_path,
                                         std::move(explicit_target),
                                         callback)) {
      return true;
    }
    CompleteDownloadTarget(download, pending->save_path,
                           /*use_intermediate_path=*/true,
                           /*update_api_save_path=*/true,
                           download::DownloadItem::TARGET_DISPOSITION_OVERWRITE,
                           std::move(*callback));
    return true;
  }

  if (!download->GetForcedFilePath().empty()) {
    ExplicitTargetCandidate explicit_target;
    explicit_target.save_path = download->GetForcedFilePath();
    if (MaybeInvokeDownloadPolicyHandler(
            download, download->GetForcedFilePath(), std::move(explicit_target),
            callback)) {
      return true;
    }
    CompleteDownloadTarget(download, download->GetForcedFilePath(),
                           /*use_intermediate_path=*/false,
                           /*update_api_save_path=*/false,
                           download::DownloadItem::TARGET_DISPOSITION_OVERWRITE,
                           std::move(*callback));
    return true;
  }

  // Try to get the save path from JS wrapper.
  base::FilePath save_path;
  GetItemSavePath(download, &save_path);
  if (!save_path.empty()) {
    ExplicitTargetCandidate explicit_target;
    explicit_target.save_path = save_path;
    if (MaybeInvokeDownloadPolicyHandler(
            download, save_path, std::move(explicit_target), callback)) {
      return true;
    }
    CompleteDownloadTarget(download, save_path, /*use_intermediate_path=*/false,
                           /*update_api_save_path=*/false,
                           download::DownloadItem::TARGET_DISPOSITION_OVERWRITE,
                           std::move(*callback));
    return true;
  }

  auto* browser_context = static_cast<ElectronBrowserContext*>(
      download_manager_->GetBrowserContext());
  base::FilePath default_download_path =
      browser_context->prefs()->GetFilePath(prefs::kDownloadDefaultDirectory);

  const bool prompt = pending ? pending->prompt : true;
  base::ThreadPool::PostTaskAndReplyWithResult(
      FROM_HERE,
      {base::MayBlock(), base::TaskPriority::BEST_EFFORT,
       base::TaskShutdownBehavior::SKIP_ON_SHUTDOWN},
      base::BindOnce(&CreateDownloadPath, download->GetURL(),
                     download->GetContentDisposition(),
                     download->GetSuggestedFilename(), download->GetMimeType(),
                     last_saved_directory_, default_download_path),
      base::BindOnce(&ElectronDownloadManagerDelegate::OnDownloadPathGenerated,
                     weak_ptr_factory_.GetWeakPtr(), download->GetGuid(),
                     std::move(*callback), prompt));
  return true;
}

bool ElectronDownloadManagerDelegate::ShouldCompleteDownload(
    download::DownloadItem* item,
    base::OnceClosure complete_callback) {
  return !api::ShouldBlockDownloadCompletionForMaxBytes(item);
}

bool ElectronDownloadManagerDelegate::ShouldOpenDownload(
    download::DownloadItem* download,
    content::DownloadOpenDelayedCallback callback) {
  return true;
}

void ElectronDownloadManagerDelegate::GetNextId(
    content::DownloadIdCallback callback) {
  static uint32_t next_id = download::DownloadItem::kInvalidId + 1;
  std::move(callback).Run(next_id++);
}

}  // namespace electron
