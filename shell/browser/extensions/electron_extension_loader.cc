// Copyright 2018 The Chromium Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "shell/browser/extensions/electron_extension_loader.h"

#include <atomic>
#include <cstdint>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

#include "base/auto_reset.h"
#include "base/base64.h"
#include "base/command_line.h"
#include "base/files/file_enumerator.h"
#include "base/files/file_path.h"
#include "base/files/file_util.h"
#include "base/functional/bind.h"
#include "base/functional/callback.h"
#include "base/functional/callback_helpers.h"
#include "base/json/json_file_value_serializer.h"
#include "base/logging.h"
#include "base/notimplemented.h"
#include "base/strings/string_number_conversions.h"
#include "base/strings/string_util.h"
#include "base/strings/utf_string_conversions.h"
#include "base/task/bind_post_task.h"
#include "base/task/sequenced_task_runner.h"
#include "base/threading/thread_restrictions.h"
#include "base/time/time.h"
#include "base/uuid.h"
#include "components/crx_file/crx_verifier.h"
#include "components/crx_file/id_util.h"
#include "components/services/unzip/content/unzip_service.h"
#include "components/services/unzip/public/cpp/unzip.h"
#include "components/services/unzip/public/mojom/unzipper.mojom.h"
#include "content/public/browser/browser_context.h"
#include "content/public/browser/browser_task_traits.h"
#include "content/public/browser/browser_thread.h"
#include "content/public/browser/service_worker_context.h"
#include "content/public/browser/storage_partition.h"
#include "extensions/browser/disable_reason.h"
#include "extensions/browser/extension_file_task_runner.h"
#include "extensions/browser/extension_pref_names.h"
#include "extensions/browser/extension_prefs.h"
#include "extensions/browser/extension_registry.h"
#include "extensions/browser/extension_util.h"
#include "extensions/browser/pref_names.h"
#include "extensions/browser/service_worker/service_worker_task_queue.h"
#include "extensions/browser/uninstall_reason.h"
#include "extensions/common/constants.h"
#include "extensions/common/error_utils.h"
#include "extensions/common/file_util.h"
#include "extensions/common/manifest_constants.h"
#include "extensions/common/manifest_handlers/background_info.h"
#include "third_party/blink/public/common/service_worker/service_worker_status_code.h"
#include "third_party/blink/public/common/storage_key/storage_key.h"

namespace extensions {

namespace {

std::pair<scoped_refptr<const Extension>, std::string> LoadUnpacked(
    const base::FilePath& extension_dir,
    int load_flags) {
  // app_shell only supports unpacked extensions.
  // NOTE: If you add packed extension support consider removing the flag
  // FOLLOW_SYMLINKS_ANYWHERE below. Packed extensions should not have symlinks.
  if (!base::DirectoryExists(extension_dir)) {
    std::string err = "Extension directory not found: " +
                      base::UTF16ToUTF8(extension_dir.LossyDisplayName());
    return std::make_pair(nullptr, err);
  }

  // remove _metadata folder. Otherwise, the following warning will be thrown
  // Cannot load extension with file or directory name _metadata.
  // Filenames starting with "_" are reserved for use by the system.
  // see: https://bugs.chromium.org/p/chromium/issues/detail?id=377278
  base::FilePath metadata_dir = extension_dir.Append(kMetadataFolder);
  if (base::DirectoryExists(metadata_dir)) {
    base::DeletePathRecursively(metadata_dir);
  }

  std::u16string load_error;
  scoped_refptr<Extension> extension = file_util::LoadExtension(
      extension_dir, extensions::mojom::ManifestLocation::kCommandLine,
      load_flags, &load_error);
  if (!extension.get()) {
    std::string err = "Loading extension at " +
                      base::UTF16ToUTF8(extension_dir.LossyDisplayName()) +
                      " failed with: " + base::UTF16ToUTF8(load_error);
    return std::make_pair(nullptr, err);
  }

  std::string warnings;
  // Log warnings.
  if (!extension->install_warnings().empty()) {
    std::string warning_prefix =
        "Warnings loading extension at " +
        base::UTF16ToUTF8(extension_dir.LossyDisplayName());

    for (const auto& warning : extension->install_warnings()) {
      std::string unrecognized_manifest_error = ErrorUtils::FormatErrorMessage(
          manifest_errors::kUnrecognizedManifestKey, warning.key);

      if (warning.message == unrecognized_manifest_error) {
        // filter kUnrecognizedManifestKey error. This error does not have any
        // impact e.g: Unrecognized manifest key 'minimum_chrome_version' etc.
        LOG(WARNING) << warning_prefix << ": " << warning.message;
      } else {
        warnings += "  " + warning.message + "\n";
      }
    }

    if (warnings != "") {
      warnings = warning_prefix + ":\n" + warnings;
    }
  }

  return std::make_pair(extension, warnings);
}

constexpr int64_t kMaxCrxFileSizeBytes = 128 * 1024 * 1024;
constexpr uint64_t kMaxCrxExtractedBytes = 256ull * 1024 * 1024;
constexpr size_t kMaxCrxArchiveEntries = 4096;

struct CrxVerifyResult {
  std::string crx_id;
  base::FilePath staging_dir;
  std::string error;
};

void DeleteDirQuietly(const base::FilePath& dir) {
  if (!dir.empty())
    base::DeletePathRecursively(dir);
}

CrxVerifyResult VerifyCrxAndPrepareStaging(
    const base::FilePath& crx_path,
    const base::FilePath& extensions_root) {
  CrxVerifyResult out;
  if (crx_path.empty() || !base::PathExists(crx_path) ||
      base::DirectoryExists(crx_path) || base::IsLink(crx_path)) {
    out.error = "Invalid or missing CRX file";
    return out;
  }

  std::optional<int64_t> file_size = base::GetFileSize(crx_path);
  if (!file_size || *file_size <= 0 || *file_size > kMaxCrxFileSizeBytes) {
    out.error = "CRX archive exceeds maximum allowed size";
    return out;
  }

  std::string public_key;
  std::string crx_id;
  const crx_file::VerifierResult verify_result = crx_file::Verify(
      crx_path, crx_file::VerifierFormat::CRX3, {}, {}, &public_key, &crx_id,
      nullptr);
  if (verify_result != crx_file::VerifierResult::OK_FULL || crx_id.empty() ||
      public_key.empty() || !crx_file::id_util::IdIsValid(crx_id)) {
    out.error = "CRX3 cryptographic signature verification failed";
    return out;
  }

  base::FilePath crx_root = extensions_root.AppendASCII("crx");
  base::FilePath staging_dir = crx_root.AppendASCII(
      ".staging_" + base::Uuid::GenerateRandomV4().AsLowercaseString());
  if (!base::CreateDirectory(staging_dir)) {
    out.error = "Failed to create CRX staging directory";
    return out;
  }

  out.crx_id = std::move(crx_id);
  out.staging_dir = std::move(staging_dir);
  return out;
}

bool ContainsSymlink(const base::FilePath& root_dir) {
  base::FileEnumerator enumerator(
      root_dir, /*recursive=*/true,
      base::FileEnumerator::FILES | base::FileEnumerator::DIRECTORIES);
  for (base::FilePath path = enumerator.Next(); !path.empty();
       path = enumerator.Next()) {
    if (base::IsLink(path))
      return true;
  }
  return false;
}

bool VerifyManifestKeyMatchesCrxId(const base::FilePath& extension_dir,
                                   const std::string& expected_crx_id) {
  base::FilePath manifest_path = extension_dir.Append(kManifestFilename);
  JSONFileValueDeserializer deserializer(manifest_path);
  std::unique_ptr<base::Value> root = deserializer.Deserialize(nullptr, nullptr);
  if (!root || !root->is_dict())
    return false;
  if (const std::string* key_b64 = root->GetDict().FindString("key")) {
    std::string decoded_key;
    if (!base::Base64Decode(*key_b64, &decoded_key) ||
        crx_file::id_util::GenerateId(decoded_key) != expected_crx_id) {
      return false;
    }
  }
  return true;
}

std::pair<scoped_refptr<const Extension>, std::string> FinalizeExtractedCrx(
    const base::FilePath& extensions_root,
    const base::FilePath& staging_dir,
    const std::string& crx_id) {
  if (ContainsSymlink(staging_dir)) {
    base::DeletePathRecursively(staging_dir);
    return std::make_pair(nullptr,
                          "Packed CRX archives must not contain symlinks");
  }

  base::FilePath metadata_dir = staging_dir.Append(kMetadataFolder);
  if (base::DirectoryExists(metadata_dir))
    base::DeletePathRecursively(metadata_dir);

  if (!VerifyManifestKeyMatchesCrxId(staging_dir, crx_id)) {
    base::DeletePathRecursively(staging_dir);
    return std::make_pair(
        nullptr, "CRX manifest key does not match verified CRX identity");
  }

  base::FilePath id_parent = extensions_root.AppendASCII("crx").AppendASCII(crx_id);
  if (!base::CreateDirectory(id_parent)) {
    base::DeletePathRecursively(staging_dir);
    return std::make_pair(nullptr, "Failed to create extension install directory");
  }

  base::FilePath dest_dir =
      id_parent.AppendASCII(base::Uuid::GenerateRandomV4().AsLowercaseString());
  if (!base::Move(staging_dir, dest_dir)) {
    base::DeletePathRecursively(staging_dir);
    return std::make_pair(nullptr, "Failed to finalize CRX install directory");
  }

  std::u16string load_error;
  scoped_refptr<Extension> extension = file_util::LoadExtension(
      dest_dir, crx_id, mojom::ManifestLocation::kInternal, Extension::NO_FLAGS,
      &load_error);
  if (!extension || extension->id() != crx_id) {
    base::DeletePathRecursively(dest_dir);
    std::string err =
        load_error.empty()
            ? "Failed to load verified CRX extension"
            : "Loading CRX extension failed: " + base::UTF16ToUTF8(load_error);
    return std::make_pair(nullptr, err);
  }
  return std::make_pair(extension, std::string());
}

void DeleteCrxDirectoryAndPruneParent(const base::FilePath& extension_dir,
                                      const base::FilePath& crx_root) {
  base::DeletePathRecursively(extension_dir);
  base::FilePath parent = extension_dir.DirName();
  if (parent != crx_root && crx_root.IsParent(parent) &&
      base::IsDirectoryEmpty(parent)) {
    base::DeleteFile(parent);
  }
}

}  // namespace

ElectronExtensionLoader::ElectronExtensionLoader(
    content::BrowserContext* browser_context)
    : browser_context_(browser_context),
      extension_registrar_(ExtensionRegistrar::Get(browser_context)) {
  extension_registrar_->Init(
      this, /*extensions_enabled=*/true, base::CommandLine::ForCurrentProcess(),
      browser_context_->GetPath().AppendASCII(kInstallDirectoryName),
      browser_context_->GetPath().AppendASCII(kUnpackedInstallDirectoryName));
}

ElectronExtensionLoader::~ElectronExtensionLoader() = default;

void ElectronExtensionLoader::LoadExtension(
    const base::FilePath& extension_dir,
    int load_flags,
    base::OnceCallback<void(const Extension*, const std::string&)> cb) {
  ++inflight_loads_;
  GetExtensionFileTaskRunner()->PostTaskAndReplyWithResult(
      FROM_HERE, base::BindOnce(&LoadUnpacked, extension_dir, load_flags),
      base::BindOnce(&ElectronExtensionLoader::FinishExtensionLoad,
                     weak_factory_.GetWeakPtr(), std::move(cb)));
}

void ElectronExtensionLoader::ReloadExtension(const ExtensionId& extension_id) {
  const Extension* extension = ExtensionRegistry::Get(browser_context_)
                                   ->GetInstalledExtension(extension_id);
  // We shouldn't be trying to reload extensions that haven't been added.
  DCHECK(extension);

  // This should always start false since it's only set here, or in
  // LoadExtensionForReload() as a result of the call below.
  DCHECK_EQ(false, did_schedule_reload_);
  base::AutoReset<bool> reset_did_schedule_reload(&did_schedule_reload_, false);

  extension_registrar_->ReloadExtensionWithQuietFailure(extension_id);
  if (did_schedule_reload_)
    return;
}

void ElectronExtensionLoader::UnloadExtension(
    const ExtensionId& extension_id,
    extensions::UnloadedExtensionReason reason) {
  auto* registry = ExtensionRegistry::Get(browser_context_);
  const Extension* existing =
      registry ? registry->GetInstalledExtension(extension_id) : nullptr;
  if (existing &&
      existing->location() == mojom::ManifestLocation::kComponent &&
      reason == extensions::UnloadedExtensionReason::UNINSTALL) {
    return;
  }
  if (inflight_loads_ > 0 &&
      reason == extensions::UnloadedExtensionReason::UNINSTALL) {
    removed_during_load_.insert(extension_id);
  }
  if (reason == extensions::UnloadedExtensionReason::UNINSTALL) {
    if (existing) {
      extension_registrar_->UninstallExtension(
          extension_id, extensions::UNINSTALL_REASON_USER_INITIATED, nullptr);
    }
    return;
  }
  extension_registrar_->RemoveExtension(extension_id, reason);
}

void ElectronExtensionLoader::InstallCrx(
    const base::FilePath& crx_path,
    const base::FilePath& extensions_root,
    base::OnceCallback<void(const Extension*, const std::string&)> cb) {
  ++inflight_loads_;
  GetExtensionFileTaskRunner()->PostTaskAndReplyWithResult(
      FROM_HERE,
      base::BindOnce(&VerifyCrxAndPrepareStaging, crx_path, extensions_root),
      base::BindOnce(
          [](base::WeakPtr<ElectronExtensionLoader> weak_self,
             const base::FilePath& crx_path,
             const base::FilePath& extensions_root,
             base::OnceCallback<void(const Extension*, const std::string&)> cb,
             CrxVerifyResult verified) {
            if (!weak_self) {
              if (!verified.staging_dir.empty()) {
                GetExtensionFileTaskRunner()->PostTask(
                    FROM_HERE,
                    base::BindOnce(&DeleteDirQuietly, verified.staging_dir));
              }
              std::move(cb).Run(nullptr, "Extension loader shut down");
              return;
            }
            weak_self->FinishCrxVerify(crx_path, extensions_root, std::move(cb),
                                       verified.crx_id, verified.staging_dir,
                                       verified.error);
          },
          weak_factory_.GetWeakPtr(), crx_path, extensions_root,
          std::move(cb)));
}

void ElectronExtensionLoader::FinishCrxVerify(
    const base::FilePath& crx_path,
    const base::FilePath& extensions_root,
    base::OnceCallback<void(const Extension*, const std::string&)> cb,
    const std::string& crx_id,
    const base::FilePath& staging_dir,
    const std::string& error) {
  if (!error.empty() || crx_id.empty() || staging_dir.empty()) {
    if (inflight_loads_ > 0 && --inflight_loads_ == 0)
      removed_during_load_.clear();
    std::move(cb).Run(nullptr, error.empty() ? "CRX verification failed" : error);
    return;
  }
  removed_during_load_.erase(crx_id);

  auto info_cb = base::BindPostTask(
      content::GetUIThreadTaskRunner({}),
      base::BindOnce(
          [](base::WeakPtr<ElectronExtensionLoader> weak_self,
             const base::FilePath& crx_path,
             const base::FilePath& extensions_root,
             base::OnceCallback<void(const Extension*, const std::string&)> cb,
             const std::string& crx_id,
             const base::FilePath& staging_dir,
             unzip::mojom::InfoPtr info) {
            bool size_ok = info && info->size_is_valid && !info->is_encrypted &&
                           info->size <= kMaxCrxExtractedBytes;
            if (!weak_self) {
              GetExtensionFileTaskRunner()->PostTask(
                  FROM_HERE, base::BindOnce(&DeleteDirQuietly, staging_dir));
              std::move(cb).Run(nullptr, "Extension loader shut down");
              return;
            }
            weak_self->OnCrxInfoReceived(crx_path, extensions_root,
                                         std::move(cb), crx_id, staging_dir,
                                         size_ok);
          },
          weak_factory_.GetWeakPtr(), crx_path, extensions_root,
          std::move(cb), crx_id, staging_dir));

  GetExtensionFileTaskRunner()->PostTask(
      FROM_HERE,
      base::BindOnce(&unzip::GetExtractedInfo, unzip::LaunchUnzipper(),
                     crx_path, std::move(info_cb)));
}

void ElectronExtensionLoader::OnCrxInfoReceived(
    const base::FilePath& crx_path,
    const base::FilePath& extensions_root,
    base::OnceCallback<void(const Extension*, const std::string&)> cb,
    const std::string& crx_id,
    const base::FilePath& staging_dir,
    bool size_ok) {
  if (!size_ok) {
    GetExtensionFileTaskRunner()->PostTask(
        FROM_HERE, base::BindOnce(&DeleteDirQuietly, staging_dir));
    if (inflight_loads_ > 0 && --inflight_loads_ == 0)
      removed_during_load_.clear();
    std::move(cb).Run(
        nullptr, "CRX archive exceeds extracted size limits or is encrypted");
    return;
  }

  auto entry_count = std::make_shared<std::atomic<size_t>>(0);
  auto extracted_bytes = std::make_shared<std::atomic<uint64_t>>(0);
  auto overflowed = std::make_shared<std::atomic<bool>>(false);
  auto cancel_holder = std::make_shared<base::OnceClosure>();

  unzip::UnzipFilterCallback filter_cb = base::BindRepeating(
      [](std::shared_ptr<std::atomic<size_t>> entry_count,
         std::shared_ptr<std::atomic<bool>> overflowed,
         const base::FilePath& rel_path) -> bool {
        if (rel_path.empty() || rel_path.IsAbsolute() ||
            rel_path.ReferencesParent()) {
          overflowed->store(true, std::memory_order_relaxed);
          return false;
        }
        auto components = rel_path.GetComponents();
        if (!components.empty() &&
            components[0] == base::FilePath(kMetadataFolder).value()) {
          return false;
        }
        if (entry_count->fetch_add(1, std::memory_order_relaxed) >=
            kMaxCrxArchiveEntries) {
          overflowed->store(true, std::memory_order_relaxed);
          return false;
        }
        return true;
      },
      entry_count, overflowed);

  unzip::UnzipListenerCallback listener_cb = base::BindRepeating(
      [](std::shared_ptr<std::atomic<uint64_t>> extracted_bytes,
         std::shared_ptr<std::atomic<bool>> overflowed,
         std::shared_ptr<base::OnceClosure> cancel_holder,
         uint64_t bytes) {
        if (extracted_bytes->fetch_add(bytes, std::memory_order_relaxed) +
                bytes >
            kMaxCrxExtractedBytes) {
          overflowed->store(true, std::memory_order_relaxed);
          if (cancel_holder && *cancel_holder)
            std::move(*cancel_holder).Run();
        }
      },
      extracted_bytes, overflowed, cancel_holder);

  auto done_cb = base::BindPostTask(
      content::GetUIThreadTaskRunner({}),
      base::BindOnce(
          [](base::WeakPtr<ElectronExtensionLoader> weak_self,
             const base::FilePath& extensions_root,
             base::OnceCallback<void(const Extension*, const std::string&)> cb,
             const std::string& crx_id,
             const base::FilePath& staging_dir,
             std::shared_ptr<std::atomic<bool>> overflowed,
             bool unzip_ok) {
            const bool did_overflow =
                overflowed->load(std::memory_order_relaxed);
            if (!weak_self) {
              GetExtensionFileTaskRunner()->PostTask(
                  FROM_HERE, base::BindOnce(&DeleteDirQuietly, staging_dir));
              std::move(cb).Run(nullptr, "Extension loader shut down");
              return;
            }
            if (!unzip_ok || did_overflow) {
              GetExtensionFileTaskRunner()->PostTask(
                  FROM_HERE, base::BindOnce(&DeleteDirQuietly, staging_dir));
              if (weak_self->inflight_loads_ > 0 &&
                  --weak_self->inflight_loads_ == 0) {
                weak_self->removed_during_load_.clear();
              }
              std::move(cb).Run(
                  nullptr,
                  did_overflow ? "CRX archive exceeded extraction limits"
                               : "Failed to extract CRX archive");
              return;
            }
            GetExtensionFileTaskRunner()->PostTaskAndReplyWithResult(
                FROM_HERE,
                base::BindOnce(&FinalizeExtractedCrx, extensions_root,
                               staging_dir, crx_id),
                base::BindOnce(&ElectronExtensionLoader::FinishExtensionLoad,
                               weak_self, std::move(cb)));
          },
          weak_factory_.GetWeakPtr(), extensions_root, std::move(cb), crx_id,
          staging_dir, overflowed));

  GetExtensionFileTaskRunner()->PostTask(
      FROM_HERE,
      base::BindOnce(
          [](const base::FilePath& crx_path,
             const base::FilePath& staging_dir,
             unzip::UnzipFilterCallback filter_cb,
             unzip::UnzipListenerCallback listener_cb,
             unzip::UnzipCallback done_cb,
             std::shared_ptr<base::OnceClosure> cancel_holder) {
            *cancel_holder = unzip::Unzip(
                unzip::LaunchUnzipper(), crx_path, staging_dir,
                unzip::mojom::UnzipOptions::New(), std::move(filter_cb),
                std::move(listener_cb), std::move(done_cb));
          },
          crx_path, staging_dir, std::move(filter_cb), std::move(listener_cb),
          std::move(done_cb), cancel_holder));
}

bool ElectronExtensionLoader::SetExtensionEnabled(
    const ExtensionId& extension_id,
    bool enabled) {
  auto* registry = ExtensionRegistry::Get(browser_context_);
  const Extension* extension =
      registry ? registry->GetInstalledExtension(extension_id) : nullptr;
  if (!extension)
    return false;
  if (!enabled &&
      extension->location() == mojom::ManifestLocation::kComponent) {
    return false;
  }
  if (enabled) {
    extension_registrar_->EnableExtension(extension_id);
  } else {
    extension_registrar_->DisableExtension(
        extension_id, {disable_reason::DISABLE_USER_ACTION});
  }
  return true;
}

bool ElectronExtensionLoader::IsExtensionEnabled(
    const ExtensionId& extension_id) const {
  auto* registry = ExtensionRegistry::Get(browser_context_);
  return registry && registry->enabled_extensions().Contains(extension_id);
}

void ElectronExtensionLoader::FinishExtensionLoad(
    base::OnceCallback<void(const Extension*, const std::string&)> cb,
    std::pair<scoped_refptr<const Extension>, std::string> result) {
  scoped_refptr<const Extension> extension = result.first;
  base::OnceClosure add_extension = base::BindOnce(
      &ElectronExtensionLoader::AddLoadedExtension, weak_factory_.GetWeakPtr(),
      std::move(cb), extension, result.second);

  // A worker registered by a previous launch keeps running the script it was
  // registered with, and the extension's files can change between launches
  // without its version changing. Unregister it so the worker is registered
  // again from the files being loaded now.
  auto* task_queue = ServiceWorkerTaskQueue::Get(browser_context_);
  if (extension && BackgroundInfo::IsServiceWorkerBased(extension.get()) &&
      task_queue->RetrieveRegisteredServiceWorkerVersion(extension->id())
          .IsValid()) {
    task_queue->RemoveRegisteredServiceWorkerInfo(extension->id());
    util::GetStoragePartitionForExtensionId(extension->id(), browser_context_)
        ->GetServiceWorkerContext()
        ->UnregisterServiceWorkerImmediately(
            extension->url(),
            blink::StorageKey::CreateFirstParty(extension->origin()),
            base::IgnoreArgs<blink::ServiceWorkerStatusCode>(
                std::move(add_extension)));
    return;
  }

  std::move(add_extension).Run();
}

void ElectronExtensionLoader::AddLoadedExtension(
    base::OnceCallback<void(const Extension*, const std::string&)> cb,
    scoped_refptr<const Extension> extension,
    const std::string& error_or_warnings) {
  const bool was_removed =
      extension && removed_during_load_.erase(extension->id()) > 0;
  if (inflight_loads_ > 0 && --inflight_loads_ == 0)
    removed_during_load_.clear();

  if (was_removed) {
    base::FilePath crx_root = browser_context_->GetPath()
                                  .AppendASCII(kInstallDirectoryName)
                                  .AppendASCII("crx");
    if (crx_root.IsParent(extension->path())) {
      GetExtensionFileTaskRunner()->PostTask(
          FROM_HERE,
          base::BindOnce(&DeleteCrxDirectoryAndPruneParent, extension->path(),
                         crx_root));
    }
    std::move(cb).Run(nullptr, "Extension was removed during load");
    return;
  }
  if (extension) {
    ExtensionPrefs* extension_prefs = ExtensionPrefs::Get(browser_context_);

    if (BackgroundInfo::IsServiceWorkerBased(extension.get())) {
      // Tell Chromium that it needs to start the extension's service worker.
      // Chromium usually does this only when an extension is first installed
      // because Chrome will restart the service worker when the browser
      // relaunches. In Electron, we make a fresh install on every app start,
      // so we need to run the fresh install logic again.
      extension_prefs->UpdateExtensionPref(
          extension.get()->id(), extensions::kPrefHasStartedServiceWorker,
          base::Value(false));
    }

    extension_registrar_->AddExtension(extension);

    // Write extension install time to ExtensionPrefs.
    // This is required by extensions::WebRequestAPI
    // which calls extensions::ExtensionPrefs::GetInstallTime.
    //
    // Implementation for writing the pref was based on
    // PreferenceAPIBase::SetExtensionControlledPref.
    {
      ExtensionPrefs::ScopedDictionaryUpdate update(
          extension_prefs, extension.get()->id(),
          extensions::pref_names::kPrefPreferences);

      auto preference = update.Create();
      const int64_t now_usec =
          base::Time::Now().since_origin().InMicroseconds();
      preference->SetString("install_time", base::NumberToString(now_usec));
    }
  }

  std::move(cb).Run(extension.get(), error_or_warnings);
}

void ElectronExtensionLoader::FinishExtensionReload(
    const ExtensionId& old_extension_id,
    std::pair<scoped_refptr<const Extension>, std::string> result) {
  scoped_refptr<const Extension> extension = result.first;
  if (extension) {
    extension_registrar_->AddExtension(extension);
  }
}

void ElectronExtensionLoader::PreAddExtension(const Extension* extension,
                                              const Extension* old_extension) {
  if (old_extension)
    return;

  // The extension might be disabled if a previous reload attempt failed. In
  // that case, we want to remove that disable reason.
  ExtensionPrefs* extension_prefs = ExtensionPrefs::Get(browser_context_);
  extension_prefs->RemoveDisableReason(extension->id(),
                                       disable_reason::DISABLE_RELOAD);
}

void ElectronExtensionLoader::PostActivateExtension(
    scoped_refptr<const Extension> extension) {}

void ElectronExtensionLoader::PostDeactivateExtension(
    scoped_refptr<const Extension> extension) {}

void ElectronExtensionLoader::PreUninstallExtension(
    scoped_refptr<const Extension> extension) {}

void ElectronExtensionLoader::PostUninstallExtension(
    scoped_refptr<const Extension> extension,
    base::OnceClosure done_callback) {
  base::FilePath crx_root = browser_context_->GetPath()
                                .AppendASCII(kInstallDirectoryName)
                                .AppendASCII("crx");
  if (extension && crx_root.IsParent(extension->path())) {
    if (done_callback) {
      GetExtensionFileTaskRunner()->PostTaskAndReply(
          FROM_HERE,
          base::BindOnce(&DeleteCrxDirectoryAndPruneParent, extension->path(),
                         crx_root),
          std::move(done_callback));
    } else {
      GetExtensionFileTaskRunner()->PostTask(
          FROM_HERE,
          base::BindOnce(&DeleteCrxDirectoryAndPruneParent, extension->path(),
                         crx_root));
    }
    return;
  }
  if (done_callback)
    std::move(done_callback).Run();
}

void ElectronExtensionLoader::DoLoadExtensionForReload(
    const ExtensionId& extension_id,
    const base::FilePath& path) {
  CHECK(!path.empty());

  // TODO(nornagon): we should save whether file access was granted
  // when loading this extension and retain it here. As is, reloading an
  // extension will cause the file access permission to be dropped.
  int load_flags = Extension::FOLLOW_SYMLINKS_ANYWHERE;
  GetExtensionFileTaskRunner()->PostTaskAndReplyWithResult(
      FROM_HERE, base::BindOnce(&LoadUnpacked, path, load_flags),
      base::BindOnce(&ElectronExtensionLoader::FinishExtensionReload,
                     weak_factory_.GetWeakPtr(), extension_id));
  did_schedule_reload_ = true;
}

void ElectronExtensionLoader::LoadExtensionForReload(
    const ExtensionId& extension_id,
    const base::FilePath& path) {
  DoLoadExtensionForReload(extension_id, path);
}

void ElectronExtensionLoader::LoadExtensionForReloadWithQuietFailure(
    const ExtensionId& extension_id,
    const base::FilePath& path) {
  DoLoadExtensionForReload(extension_id, path);
}

void ElectronExtensionLoader::ShowExtensionDisabledError(
    const Extension* extension,
    bool is_remote_install) {}

bool ElectronExtensionLoader::CanEnableExtension(const Extension* extension) {
  return true;
}

bool ElectronExtensionLoader::CanDisableExtension(const Extension* extension) {
  if (extension &&
      extension->location() == mojom::ManifestLocation::kComponent) {
    return false;
  }
  return true;
}

void ElectronExtensionLoader::GrantActivePermissions(
    const Extension* extension) {
  NOTIMPLEMENTED();
}

}  // namespace extensions
