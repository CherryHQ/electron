// Copyright 2018 The Chromium Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "shell/browser/extensions/electron_extension_loader.h"

#include <memory>
#include <optional>
#include <utility>
#include <vector>

#include "base/auto_reset.h"
#include "base/base64.h"
#include "base/command_line.h"
#include "base/containers/flat_set.h"
#include "base/files/file_enumerator.h"
#include "base/files/file_path.h"
#include "base/files/file_util.h"
#include "base/functional/bind.h"
#include "base/functional/callback.h"
#include "base/functional/callback_helpers.h"
#include "base/logging.h"
#include "base/notimplemented.h"
#include "base/strings/string_number_conversions.h"
#include "base/strings/utf_string_conversions.h"
#include "base/task/sequenced_task_runner.h"
#include "base/threading/thread_restrictions.h"
#include "base/time/time.h"
#include "base/uuid.h"
#include "base/values.h"
#include "base/version.h"
#include "components/crx_file/crx_verifier.h"
#include "components/crx_file/id_util.h"
#include "components/sync/model/string_ordinal.h"
#include "content/public/browser/browser_context.h"
#include "content/public/browser/browser_task_traits.h"
#include "content/public/browser/browser_thread.h"
#include "content/public/browser/service_worker_context.h"
#include "content/public/browser/storage_partition.h"
#include "extensions/browser/crx_file_info.h"
#include "extensions/browser/disable_reason.h"
#include "extensions/browser/extension_file_task_runner.h"
#include "extensions/browser/extension_pref_names.h"
#include "extensions/browser/extension_prefs.h"
#include "extensions/browser/extension_registry.h"
#include "extensions/browser/extension_util.h"
#include "extensions/browser/install/crx_install_error.h"
#include "extensions/browser/install_flag.h"
#include "extensions/browser/pref_names.h"
#include "extensions/browser/sandboxed_unpacker.h"
#include "extensions/browser/service_worker/service_worker_task_queue.h"
#include "extensions/browser/uninstall_reason.h"
#include "extensions/common/constants.h"
#include "extensions/common/error_utils.h"
#include "extensions/common/file_util.h"
#include "extensions/common/manifest_constants.h"
#include "extensions/common/manifest_handlers/background_info.h"
#include "shell/browser/extensions/electron_extension_browser_host.h"
#include "third_party/blink/public/common/service_worker/service_worker_status_code.h"
#include "third_party/blink/public/common/storage_key/storage_key.h"
#include "third_party/skia/include/core/SkBitmap.h"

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

bool ContainsSymlink(const base::FilePath& root_dir);

std::pair<scoped_refptr<const Extension>, std::string> LoadCrxExtension(
    const base::FilePath& extension_dir,
    const ExtensionId& extension_id) {
  if (!base::DirectoryExists(extension_dir)) {
    return std::make_pair(nullptr, "CRX install directory not found");
  }
  if (ContainsSymlink(extension_dir)) {
    return std::make_pair(nullptr,
                          "Packed CRX archives must not contain symlinks");
  }
  std::u16string load_error;
  scoped_refptr<Extension> loaded = file_util::LoadExtension(
      extension_dir, extension_id, mojom::ManifestLocation::kInternal,
      Extension::NO_FLAGS, &load_error);
  if (!loaded || loaded->id() != extension_id) {
    std::string err =
        load_error.empty()
            ? "Failed to load verified CRX extension"
            : "Loading CRX extension failed: " + base::UTF16ToUTF8(load_error);
    return std::make_pair(nullptr, std::move(err));
  }
  return std::make_pair(loaded, std::string());
}

void DeleteDirQuietly(const base::FilePath& dir) {
  if (!dir.empty())
    base::DeletePathRecursively(dir);
}

bool IsContainedInCrxRoot(const base::FilePath& crx_root,
                          const base::FilePath& path) {
  return !path.empty() && !path.ReferencesParent() && crx_root.IsParent(path);
}

bool ContainsSymlink(const base::FilePath& root_dir) {
  int file_type =
      base::FileEnumerator::FILES | base::FileEnumerator::DIRECTORIES;
#if BUILDFLAG(IS_POSIX)
  file_type |= base::FileEnumerator::SHOW_SYM_LINKS;
#endif
  base::FileEnumerator enumerator(root_dir, /*recursive=*/true, file_type);
  for (base::FilePath path = enumerator.Next(); !path.empty();
       path = enumerator.Next()) {
    if (base::IsLink(path))
      return true;
  }
  return false;
}

bool HasMismatchedManifestKey(const base::DictValue* original_manifest,
                              const std::string& expected_crx_id) {
  if (!original_manifest)
    return false;
  if (const std::string* key_b64 = original_manifest->FindString("key")) {
    std::string decoded_key;
    if (!base::Base64Decode(*key_b64, &decoded_key) ||
        crx_file::id_util::GenerateId(decoded_key) != expected_crx_id) {
      return true;
    }
  }
  return false;
}

void DeleteCrxDirectoryAndPruneParent(const base::FilePath& extension_dir,
                                      const base::FilePath& crx_root) {
  if (!IsContainedInCrxRoot(crx_root, extension_dir))
    return;
  base::DeletePathRecursively(extension_dir);
  base::FilePath parent = extension_dir.DirName();
  if (parent != crx_root && IsContainedInCrxRoot(crx_root, parent) &&
      base::IsDirectoryEmpty(parent)) {
    base::DeleteFile(parent);
  }
}

bool IsCrxDowngrade(content::BrowserContext* browser_context,
                    const Extension* extension) {
  if (!extension || extension->location() != mojom::ManifestLocation::kInternal)
    return false;
  auto* registry = ExtensionRegistry::Get(browser_context);
  const Extension* old_extension =
      registry ? registry->GetInstalledExtension(extension->id()) : nullptr;
  if (old_extension)
    return extension->version().CompareTo(old_extension->version()) < 0;

  if (auto* prefs = ExtensionPrefs::Get(browser_context)) {
    if (prefs->GetInstalledExtensionInfo(extension->id()).has_value()) {
      base::Version persisted_version(prefs->GetVersionString(extension->id()));
      return persisted_version.IsValid() &&
             extension->version().CompareTo(persisted_version) < 0;
    }
  }
  return false;
}

}  // namespace

class ElectronExtensionLoader::CrxUnpackerClient
    : public SandboxedUnpackerClient {
 public:
  CrxUnpackerClient(
      base::WeakPtr<ElectronExtensionLoader> weak_loader,
      uint64_t load_seq,
      const base::FilePath& extensions_root,
      base::OnceCallback<void(const Extension*, const std::string&)> callback)
      : weak_loader_(std::move(weak_loader)),
        load_seq_(load_seq),
        extensions_root_(extensions_root),
        callback_(std::move(callback)) {}

  void ReportInvalidFile(std::string error) {
    PostResultToUI(nullptr, std::move(error), {}, base::FilePath());
  }

  // SandboxedUnpackerClient:
  void OnUnpackSuccess(const base::FilePath& temp_dir,
                       const base::FilePath& extension_root,
                       std::unique_ptr<base::DictValue> original_manifest,
                       const Extension* extension,
                       const SkBitmap& install_icon,
                       base::DictValue ruleset_install_prefs) override {
    base::ScopedClosureRunner cleanup_temp_dir(
        base::BindOnce(&DeleteDirQuietly, temp_dir));

    if (!extension || !crx_file::id_util::IdIsValid(extension->id())) {
      PostResultToUI(nullptr, "Invalid CRX extension metadata", {},
                     base::FilePath());
      return;
    }

    if (ContainsSymlink(extension_root)) {
      PostResultToUI(nullptr, "Packed CRX archives must not contain symlinks",
                     {}, base::FilePath());
      return;
    }

    if (HasMismatchedManifestKey(original_manifest.get(), extension->id())) {
      PostResultToUI(nullptr,
                     "CRX manifest key does not match verified CRX identity",
                     {}, base::FilePath());
      return;
    }

    base::FilePath crx_root = extensions_root_.AppendASCII("crx");
    base::FilePath id_parent = crx_root.AppendASCII(extension->id());
    if (!base::CreateDirectory(id_parent)) {
      PostResultToUI(nullptr, "Failed to create extension install directory",
                     {}, base::FilePath());
      return;
    }

    base::FilePath dest_dir = id_parent.AppendASCII(
        base::Uuid::GenerateRandomV4().AsLowercaseString());
    if (!base::Move(extension_root, dest_dir)) {
      PostResultToUI(nullptr, "Failed to finalize CRX install directory", {},
                     base::FilePath());
      return;
    }

    auto [loaded, err] = LoadCrxExtension(dest_dir, extension->id());
    if (!loaded) {
      DeleteCrxDirectoryAndPruneParent(dest_dir, crx_root);
      PostResultToUI(nullptr, std::move(err), {}, base::FilePath());
      return;
    }

    PostResultToUI(std::move(loaded), std::string(),
                   std::move(ruleset_install_prefs), dest_dir);
  }

  void OnUnpackFailure(const CrxInstallError& error) override {
    std::string message = base::UTF16ToUTF8(error.message());
    if (message.empty())
      message = "CRX installation failed";
    PostResultToUI(nullptr, std::move(message), {}, base::FilePath());
  }

 protected:
  ~CrxUnpackerClient() override = default;

 private:
  void PostResultToUI(scoped_refptr<const Extension> extension,
                      std::string error,
                      base::DictValue ruleset_install_prefs,
                      base::FilePath cleanup_dir_if_shutdown) {
    if (!callback_)
      return;
    content::GetUIThreadTaskRunner({})->PostTask(
        FROM_HERE,
        base::BindOnce(
            [](base::WeakPtr<ElectronExtensionLoader> weak_loader, uint64_t seq,
               base::FilePath extensions_root,
               base::OnceCallback<void(const Extension*, const std::string&)>
                   cb,
               scoped_refptr<const Extension> extension, std::string error,
               base::DictValue ruleset_install_prefs,
               base::FilePath cleanup_dir_if_shutdown) {
              if (!weak_loader) {
                if (!cleanup_dir_if_shutdown.empty()) {
                  GetExtensionFileTaskRunner()->PostTask(
                      FROM_HERE,
                      base::BindOnce(&DeleteCrxDirectoryAndPruneParent,
                                     cleanup_dir_if_shutdown,
                                     extensions_root.AppendASCII("crx")));
                }
                std::move(cb).Run(nullptr, "Extension loader shut down");
                return;
              }
              weak_loader->FinishExtensionLoadWithRulesets(
                  seq, std::move(cb),
                  std::make_pair(std::move(extension), std::move(error)),
                  std::move(ruleset_install_prefs));
            },
            weak_loader_, load_seq_, extensions_root_, std::move(callback_),
            std::move(extension), std::move(error),
            std::move(ruleset_install_prefs),
            std::move(cleanup_dir_if_shutdown)));
  }

  base::WeakPtr<ElectronExtensionLoader> weak_loader_;
  uint64_t load_seq_ = 0;
  base::FilePath extensions_root_;
  base::OnceCallback<void(const Extension*, const std::string&)> callback_;
};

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
  const uint64_t load_seq = next_load_seq_++;
  ++inflight_loads_;
  GetExtensionFileTaskRunner()->PostTaskAndReplyWithResult(
      FROM_HERE, base::BindOnce(&LoadUnpacked, extension_dir, load_flags),
      base::BindOnce(
          [](base::WeakPtr<ElectronExtensionLoader> weak_loader, uint64_t seq,
             base::OnceCallback<void(const Extension*, const std::string&)> cb,
             std::pair<scoped_refptr<const Extension>, std::string> result) {
            if (!weak_loader) {
              std::move(cb).Run(nullptr, "Extension loader shut down");
              return;
            }
            weak_loader->FinishExtensionLoad(seq, std::move(cb),
                                             std::move(result));
          },
          weak_factory_.GetWeakPtr(), load_seq, std::move(cb)));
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
  if (existing && existing->location() == mojom::ManifestLocation::kComponent &&
      reason == extensions::UnloadedExtensionReason::UNINSTALL) {
    return;
  }
  if (inflight_loads_ > 0 &&
      reason == extensions::UnloadedExtensionReason::UNINSTALL) {
    uninstalled_before_seq_[extension_id] = next_load_seq_++;
  }
  if (reason == extensions::UnloadedExtensionReason::UNINSTALL) {
    if (existing) {
      extension_registrar_->UninstallExtension(
          extension_id, extensions::UNINSTALL_REASON_USER_INITIATED, nullptr);
    } else {
      auto* prefs = ExtensionPrefs::Get(browser_context_);
      auto info =
          prefs ? prefs->GetInstalledExtensionInfo(extension_id) : std::nullopt;
      base::FilePath crx_root = browser_context_->GetPath()
                                    .AppendASCII(kInstallDirectoryName)
                                    .AppendASCII("crx");
      if (info) {
        prefs->OnExtensionUninstalled(extension_id, info->extension_location,
                                      /*external_uninstall=*/false);
        if (info->extension_location == mojom::ManifestLocation::kInternal &&
            IsContainedInCrxRoot(crx_root, info->extension_path)) {
          GetExtensionFileTaskRunner()->PostTask(
              FROM_HERE, base::BindOnce(&DeleteCrxDirectoryAndPruneParent,
                                        info->extension_path, crx_root));
        }
      }
      if (crx_file::id_util::IdIsValid(extension_id)) {
        GetExtensionFileTaskRunner()->PostTask(
            FROM_HERE, base::BindOnce(&DeleteDirQuietly,
                                      crx_root.AppendASCII(extension_id)));
      }
      if (auto* host = ElectronExtensionBrowserHost::FromBrowserContextIfExists(
              browser_context_)) {
        host->ClearExtensionState(extension_id);
      }
    }
    return;
  }
  extension_registrar_->RemoveExtension(extension_id, reason);
}

void ElectronExtensionLoader::InstallCrx(
    const base::FilePath& crx_path,
    const base::FilePath& extensions_root,
    base::OnceCallback<void(const Extension*, const std::string&)> cb) {
  const uint64_t load_seq = next_load_seq_++;
  ++inflight_loads_;
  auto client = base::MakeRefCounted<CrxUnpackerClient>(
      weak_factory_.GetWeakPtr(), load_seq, extensions_root, std::move(cb));
  auto unpacker = base::MakeRefCounted<SandboxedUnpacker>(
      mojom::ManifestLocation::kInternal, Extension::NO_FLAGS, extensions_root,
      GetExtensionFileTaskRunner(), client.get());
  GetExtensionFileTaskRunner()->PostTask(
      FROM_HERE,
      base::BindOnce(
          [](const base::FilePath& crx_path,
             scoped_refptr<CrxUnpackerClient> client,
             scoped_refptr<SandboxedUnpacker> unpacker) {
            if (crx_path.empty() || !base::PathExists(crx_path) ||
                base::DirectoryExists(crx_path) || base::IsLink(crx_path)) {
              client->ReportInvalidFile("Invalid or missing CRX file");
              return;
            }
            unpacker->StartWithCrx(
                CRXFileInfo(crx_path, crx_file::VerifierFormat::CRX3));
          },
          crx_path, std::move(client), std::move(unpacker)));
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
    uint64_t load_seq,
    base::OnceCallback<void(const Extension*, const std::string&)> cb,
    std::pair<scoped_refptr<const Extension>, std::string> result) {
  FinishExtensionLoadWithRulesets(load_seq, std::move(cb), std::move(result),
                                  {});
}

void ElectronExtensionLoader::FinishExtensionLoadWithRulesets(
    uint64_t load_seq,
    base::OnceCallback<void(const Extension*, const std::string&)> cb,
    std::pair<scoped_refptr<const Extension>, std::string> result,
    base::DictValue ruleset_install_prefs) {
  scoped_refptr<const Extension> extension = result.first;
  base::FilePath crx_root = browser_context_->GetPath()
                                .AppendASCII(kInstallDirectoryName)
                                .AppendASCII("crx");
  base::OnceClosure add_extension = base::BindOnce(
      [](base::WeakPtr<ElectronExtensionLoader> weak_loader, uint64_t seq,
         base::FilePath crx_root_dir,
         base::OnceCallback<void(const Extension*, const std::string&)> done,
         scoped_refptr<const Extension> ext, std::string warnings,
         base::DictValue prefs_dict) {
        if (!weak_loader) {
          if (ext && ext->location() == mojom::ManifestLocation::kInternal &&
              IsContainedInCrxRoot(crx_root_dir, ext->path())) {
            GetExtensionFileTaskRunner()->PostTask(
                FROM_HERE, base::BindOnce(&DeleteCrxDirectoryAndPruneParent,
                                          ext->path(), crx_root_dir));
          }
          std::move(done).Run(nullptr, "Extension loader shut down");
          return;
        }
        weak_loader->AddLoadedExtension(seq, std::move(done), std::move(ext),
                                        warnings, std::move(prefs_dict));
      },
      weak_factory_.GetWeakPtr(), load_seq, crx_root, std::move(cb), extension,
      result.second, std::move(ruleset_install_prefs));

  bool was_removed = false;
  if (extension) {
    if (auto it = uninstalled_before_seq_.find(extension->id());
        it != uninstalled_before_seq_.end() && load_seq < it->second) {
      was_removed = true;
    }
  }

  // A worker registered by a previous launch keeps running the script it was
  // registered with, and the extension's files can change between launches
  // without its version changing. Unregister it so the worker is registered
  // again from the files being loaded now.
  auto* task_queue = ServiceWorkerTaskQueue::Get(browser_context_);
  if (extension && !was_removed &&
      !IsCrxDowngrade(browser_context_, extension.get()) &&
      BackgroundInfo::IsServiceWorkerBased(extension.get()) &&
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
    uint64_t load_seq,
    base::OnceCallback<void(const Extension*, const std::string&)> cb,
    scoped_refptr<const Extension> extension,
    const std::string& error_or_warnings,
    base::DictValue ruleset_install_prefs) {
  bool was_removed = false;
  if (extension) {
    if (auto it = uninstalled_before_seq_.find(extension->id());
        it != uninstalled_before_seq_.end() && load_seq < it->second) {
      was_removed = true;
    }
  }
  if (inflight_loads_ > 0 && --inflight_loads_ == 0) {
    uninstalled_before_seq_.clear();
    reload_invalidated_before_seq_.clear();
  }

  if (was_removed) {
    base::FilePath crx_root = browser_context_->GetPath()
                                  .AppendASCII(kInstallDirectoryName)
                                  .AppendASCII("crx");
    if (extension->location() == mojom::ManifestLocation::kInternal &&
        IsContainedInCrxRoot(crx_root, extension->path())) {
      GetExtensionFileTaskRunner()->PostTaskAndReply(
          FROM_HERE,
          base::BindOnce(&DeleteCrxDirectoryAndPruneParent, extension->path(),
                         crx_root),
          base::BindOnce(std::move(cb), nullptr,
                         "Extension was removed during load"));
      return;
    }
    std::move(cb).Run(nullptr, "Extension was removed during load");
    return;
  }
  if (IsCrxDowngrade(browser_context_, extension.get())) {
    base::FilePath crx_root = browser_context_->GetPath()
                                  .AppendASCII(kInstallDirectoryName)
                                  .AppendASCII("crx");
    if (IsContainedInCrxRoot(crx_root, extension->path())) {
      GetExtensionFileTaskRunner()->PostTaskAndReply(
          FROM_HERE,
          base::BindOnce(&DeleteCrxDirectoryAndPruneParent, extension->path(),
                         crx_root),
          base::BindOnce(std::move(cb), nullptr,
                         "Cannot downgrade an installed CRX extension to an "
                         "older version"));
      return;
    }
    std::move(cb).Run(
        nullptr,
        "Cannot downgrade an installed CRX extension to an older version");
    return;
  }

  if (extension) {
    if (inflight_loads_ > 0)
      reload_invalidated_before_seq_[extension->id()] = next_load_seq_++;
    ExtensionPrefs* extension_prefs = ExtensionPrefs::Get(browser_context_);
    base::FilePath old_crx_path;

    if (extension->location() == mojom::ManifestLocation::kInternal) {
      auto* registry = ExtensionRegistry::Get(browser_context_);
      const Extension* old_extension =
          registry ? registry->GetInstalledExtension(extension->id()) : nullptr;
      auto installed_info =
          extension_prefs->GetInstalledExtensionInfo(extension->id());
      const bool has_existing =
          old_extension != nullptr || installed_info.has_value();
      if (old_extension &&
          old_extension->location() == mojom::ManifestLocation::kInternal) {
        old_crx_path = old_extension->path();
      } else if (installed_info && installed_info->extension_location ==
                                       mojom::ManifestLocation::kInternal) {
        old_crx_path = installed_info->extension_path;
      }
      base::flat_set<int> disable_reasons;
      if (has_existing) {
        for (const auto reason :
             extension_prefs->GetDisableReasons(extension->id())) {
          disable_reasons.insert(static_cast<int>(reason));
        }
      }
      extension_prefs->OnExtensionInstalled(extension.get(), disable_reasons,
                                            syncer::StringOrdinal(),
                                            kInstallFlagNone,
                                            /*install_parameter=*/std::string(),
                                            std::move(ruleset_install_prefs));
    }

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

    if (!old_crx_path.empty() && old_crx_path != extension->path()) {
      base::FilePath crx_root = browser_context_->GetPath()
                                    .AppendASCII(kInstallDirectoryName)
                                    .AppendASCII("crx");
      if (IsContainedInCrxRoot(crx_root, old_crx_path)) {
        GetExtensionFileTaskRunner()->PostTaskAndReply(
            FROM_HERE,
            base::BindOnce(&DeleteCrxDirectoryAndPruneParent, old_crx_path,
                           crx_root),
            base::BindOnce(
                [](base::OnceCallback<void(const Extension*,
                                           const std::string&)> done,
                   scoped_refptr<const Extension> ext, std::string warnings) {
                  std::move(done).Run(ext.get(), warnings);
                },
                std::move(cb), extension, error_or_warnings));
        return;
      }
    }
  }

  std::move(cb).Run(extension.get(), error_or_warnings);
}

void ElectronExtensionLoader::FinishExtensionReload(
    const ExtensionId& old_extension_id,
    uint64_t reload_seq,
    std::pair<scoped_refptr<const Extension>, std::string> result) {
  bool was_invalidated = false;
  if (auto it = uninstalled_before_seq_.find(old_extension_id);
      it != uninstalled_before_seq_.end() && reload_seq < it->second) {
    was_invalidated = true;
  }
  if (auto it = reload_invalidated_before_seq_.find(old_extension_id);
      it != reload_invalidated_before_seq_.end() && reload_seq < it->second) {
    was_invalidated = true;
  }
  if (inflight_loads_ > 0 && --inflight_loads_ == 0) {
    uninstalled_before_seq_.clear();
    reload_invalidated_before_seq_.clear();
  }

  scoped_refptr<const Extension> extension = result.first;
  if (was_invalidated || !extension || extension->id() != old_extension_id ||
      IsCrxDowngrade(browser_context_, extension.get())) {
    return;
  }
  if (extension->location() == mojom::ManifestLocation::kInternal) {
    auto* prefs = ExtensionPrefs::Get(browser_context_);
    auto installed_info =
        prefs ? prefs->GetInstalledExtensionInfo(old_extension_id)
              : std::nullopt;
    if (!installed_info ||
        installed_info->extension_path != extension->path()) {
      return;
    }
  }
  extension_registrar_->AddExtension(extension);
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
  if (extension &&
      extension->location() == mojom::ManifestLocation::kInternal &&
      IsContainedInCrxRoot(crx_root, extension->path())) {
    if (done_callback) {
      GetExtensionFileTaskRunner()->PostTaskAndReply(
          FROM_HERE,
          base::BindOnce(&DeleteCrxDirectoryAndPruneParent, extension->path(),
                         crx_root),
          std::move(done_callback));
    } else {
      GetExtensionFileTaskRunner()->PostTask(
          FROM_HERE, base::BindOnce(&DeleteCrxDirectoryAndPruneParent,
                                    extension->path(), crx_root));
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

  base::FilePath crx_root = browser_context_->GetPath()
                                .AppendASCII(kInstallDirectoryName)
                                .AppendASCII("crx");
  bool is_crx = false;
  auto* registry = ExtensionRegistry::Get(browser_context_);
  if (const Extension* installed =
          registry ? registry->GetInstalledExtension(extension_id) : nullptr) {
    is_crx = installed->location() == mojom::ManifestLocation::kInternal;
  } else if (auto* prefs = ExtensionPrefs::Get(browser_context_)) {
    auto info = prefs->GetInstalledExtensionInfo(extension_id);
    if (info &&
        info->extension_location == mojom::ManifestLocation::kInternal &&
        info->extension_path == path && IsContainedInCrxRoot(crx_root, path)) {
      is_crx = true;
    }
  }

  const uint64_t reload_seq = next_load_seq_++;
  ++inflight_loads_;
  if (is_crx) {
    GetExtensionFileTaskRunner()->PostTaskAndReplyWithResult(
        FROM_HERE, base::BindOnce(&LoadCrxExtension, path, extension_id),
        base::BindOnce(&ElectronExtensionLoader::FinishExtensionReload,
                       weak_factory_.GetWeakPtr(), extension_id, reload_seq));
  } else {
    // TODO(nornagon): we should save whether file access was granted
    // when loading this extension and retain it here. As is, reloading an
    // extension will cause the file access permission to be dropped.
    int load_flags = Extension::FOLLOW_SYMLINKS_ANYWHERE;
    GetExtensionFileTaskRunner()->PostTaskAndReplyWithResult(
        FROM_HERE, base::BindOnce(&LoadUnpacked, path, load_flags),
        base::BindOnce(&ElectronExtensionLoader::FinishExtensionReload,
                       weak_factory_.GetWeakPtr(), extension_id, reload_seq));
  }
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
