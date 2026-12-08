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
#include "base/logging.h"
#include "base/notimplemented.h"
#include "base/strings/string_number_conversions.h"
#include "base/strings/utf_string_conversions.h"
#include "base/task/bind_post_task.h"
#include "base/task/sequenced_task_runner.h"
#include "base/threading/thread_restrictions.h"
#include "base/time/time.h"
#include "base/uuid.h"
#include "base/values.h"
#include "components/crx_file/crx_verifier.h"
#include "components/crx_file/id_util.h"
#include "components/services/unzip/content/unzip_service.h"
#include "components/services/unzip/public/cpp/unzip.h"
#include "components/services/unzip/public/mojom/unzipper.mojom.h"
#include "components/sync/model/string_ordinal.h"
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

constexpr int64_t kMaxCrxFileSizeBytes = 128 * 1024 * 1024;
constexpr uint64_t kMaxCrxExtractedBytes = 256ull * 1024 * 1024;
constexpr size_t kMaxCrxArchiveEntries = 4096;

struct CrxSnapshotVerifyResult {
  std::string crx_id;
  std::string public_key;
  base::FilePath staging_dir;
  base::FilePath snapshot_path;
  base::FilePath unpacked_dir;
  std::string error;
};

void DeleteDirQuietly(const base::FilePath& dir) {
  if (!dir.empty())
    base::DeletePathRecursively(dir);
}

CrxSnapshotVerifyResult CopyAndVerifyCrxSnapshot(
    const base::FilePath& crx_path,
    const base::FilePath& extensions_root) {
  CrxSnapshotVerifyResult out;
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

  base::FilePath crx_root = extensions_root.AppendASCII("crx");
  base::FilePath staging_dir = crx_root.AppendASCII(
      ".staging_" + base::Uuid::GenerateRandomV4().AsLowercaseString());
  if (!base::CreateDirectory(staging_dir)) {
    out.error = "Failed to create CRX staging directory";
    return out;
  }

  base::FilePath snapshot_path = staging_dir.AppendASCII("package.crx");
  if (!base::CopyFile(crx_path, snapshot_path)) {
    DeleteDirQuietly(staging_dir);
    out.error = "Failed to copy CRX archive to private snapshot";
    return out;
  }

  std::string public_key;
  std::string crx_id;
  const crx_file::VerifierResult verify_result =
      crx_file::Verify(snapshot_path, crx_file::VerifierFormat::CRX3, {}, {},
                       &public_key, &crx_id, nullptr);
  if (verify_result != crx_file::VerifierResult::OK_FULL || crx_id.empty() ||
      public_key.empty() || !crx_file::id_util::IdIsValid(crx_id)) {
    DeleteDirQuietly(staging_dir);
    out.error = "CRX3 cryptographic signature verification failed";
    return out;
  }

  base::FilePath unpacked_dir = staging_dir.AppendASCII("unpacked");
  if (!base::CreateDirectory(unpacked_dir)) {
    DeleteDirQuietly(staging_dir);
    out.error = "Failed to create CRX unpack directory";
    return out;
  }

  out.crx_id = std::move(crx_id);
  out.public_key = std::move(public_key);
  out.staging_dir = std::move(staging_dir);
  out.snapshot_path = std::move(snapshot_path);
  out.unpacked_dir = std::move(unpacked_dir);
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
  base::DeletePathRecursively(extension_dir);
  base::FilePath parent = extension_dir.DirName();
  if (parent != crx_root && crx_root.IsParent(parent) &&
      base::IsDirectoryEmpty(parent)) {
    base::DeleteFile(parent);
  }
}

}  // namespace

class ElectronExtensionLoader::CrxUnpackerClient
    : public SandboxedUnpackerClient {
 public:
  CrxUnpackerClient(
      base::WeakPtr<ElectronExtensionLoader> weak_loader,
      const base::FilePath& extensions_root,
      const base::FilePath& staging_dir,
      base::OnceCallback<void(const Extension*, const std::string&)> callback)
      : weak_loader_(std::move(weak_loader)),
        extensions_root_(extensions_root),
        staging_dir_(staging_dir),
        callback_(std::move(callback)) {}

  void ReportPrecheckError(std::string error) {
    DeleteDirQuietly(staging_dir_);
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
    base::ScopedClosureRunner cleanup_staging_dir(
        base::BindOnce(&DeleteDirQuietly, staging_dir_));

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

    std::u16string load_error;
    scoped_refptr<Extension> loaded = file_util::LoadExtension(
        dest_dir, extension->id(), mojom::ManifestLocation::kInternal,
        Extension::NO_FLAGS, &load_error);
    if (!loaded || loaded->id() != extension->id()) {
      DeleteCrxDirectoryAndPruneParent(dest_dir, crx_root);
      std::string err = load_error.empty()
                            ? "Failed to load verified CRX extension"
                            : "Loading CRX extension failed: " +
                                  base::UTF16ToUTF8(load_error);
      PostResultToUI(nullptr, std::move(err), {}, base::FilePath());
      return;
    }

    PostResultToUI(std::move(loaded), std::string(),
                   std::move(ruleset_install_prefs), dest_dir);
  }

  void OnUnpackFailure(const CrxInstallError& error) override {
    DeleteDirQuietly(staging_dir_);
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
            [](base::WeakPtr<ElectronExtensionLoader> weak_loader,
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
                  std::move(cb),
                  std::make_pair(std::move(extension), std::move(error)),
                  std::move(ruleset_install_prefs));
            },
            weak_loader_, extensions_root_, std::move(callback_),
            std::move(extension), std::move(error),
            std::move(ruleset_install_prefs),
            std::move(cleanup_dir_if_shutdown)));
  }

  base::WeakPtr<ElectronExtensionLoader> weak_loader_;
  base::FilePath extensions_root_;
  base::FilePath staging_dir_;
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
  if (existing && existing->location() == mojom::ManifestLocation::kComponent &&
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
      base::BindOnce(&CopyAndVerifyCrxSnapshot, crx_path, extensions_root),
      base::BindOnce(
          [](base::WeakPtr<ElectronExtensionLoader> weak_self,
             const base::FilePath& extensions_root,
             base::OnceCallback<void(const Extension*, const std::string&)> cb,
             CrxSnapshotVerifyResult verified) {
            if (!weak_self) {
              if (!verified.staging_dir.empty()) {
                GetExtensionFileTaskRunner()->PostTask(
                    FROM_HERE,
                    base::BindOnce(&DeleteDirQuietly, verified.staging_dir));
              }
              std::move(cb).Run(nullptr, "Extension loader shut down");
              return;
            }
            if (!verified.error.empty() || verified.crx_id.empty() ||
                verified.public_key.empty() || verified.staging_dir.empty()) {
              weak_self->FinishExtensionLoad(
                  std::move(cb),
                  std::make_pair(nullptr, verified.error.empty()
                                              ? "CRX verification failed"
                                              : verified.error));
              return;
            }

            // Validate extracted size limits on the private snapshot before
            // bounded extraction, then hand the unpacked tree to
            // SandboxedUnpacker::StartWithDirectory for sanitization and DNR
            // ruleset indexing.
            const base::FilePath snapshot_path_for_info =
                verified.snapshot_path;
            auto info_cb = base::BindPostTask(
                content::GetUIThreadTaskRunner({}),
                base::BindOnce(
                    [](base::WeakPtr<ElectronExtensionLoader> weak_loader,
                       const base::FilePath& extensions_root,
                       base::OnceCallback<void(const Extension*,
                                               const std::string&)> cb,
                       CrxSnapshotVerifyResult snapshot,
                       unzip::mojom::InfoPtr info) {
                      bool size_ok = info && info->size_is_valid &&
                                     !info->is_encrypted &&
                                     info->size <= kMaxCrxExtractedBytes;
                      if (!weak_loader || !size_ok) {
                        GetExtensionFileTaskRunner()->PostTask(
                            FROM_HERE, base::BindOnce(&DeleteDirQuietly,
                                                      snapshot.staging_dir));
                        if (!weak_loader) {
                          std::move(cb).Run(nullptr,
                                            "Extension loader shut down");
                          return;
                        }
                        weak_loader->FinishExtensionLoad(
                            std::move(cb),
                            std::make_pair(nullptr,
                                           "CRX archive exceeds extracted size "
                                           "limits or is encrypted"));
                        return;
                      }

                      auto entry_count =
                          std::make_shared<std::atomic<size_t>>(0);
                      auto extracted_bytes =
                          std::make_shared<std::atomic<uint64_t>>(0);
                      auto overflowed =
                          std::make_shared<std::atomic<bool>>(false);
                      auto cancel_holder =
                          std::make_shared<base::OnceClosure>();

                      unzip::UnzipFilterCallback filter_cb =
                          base::BindRepeating(
                              [](std::shared_ptr<std::atomic<size_t>>
                                     entry_count,
                                 std::shared_ptr<std::atomic<bool>> overflowed,
                                 const base::FilePath& rel_path) -> bool {
                                if (rel_path.empty() || rel_path.IsAbsolute() ||
                                    rel_path.ReferencesParent()) {
                                  overflowed->store(true,
                                                    std::memory_order_relaxed);
                                  return false;
                                }
                                auto components = rel_path.GetComponents();
                                if (!components.empty() &&
                                    components[0] ==
                                        base::FilePath(kMetadataFolder)
                                            .value()) {
                                  return false;
                                }
                                if (base::FilePath::CompareEqualIgnoreCase(
                                        rel_path.FinalExtension(),
                                        FILE_PATH_LITERAL(".exe"))) {
                                  return false;
                                }
                                if (entry_count->fetch_add(
                                        1, std::memory_order_relaxed) >=
                                    kMaxCrxArchiveEntries) {
                                  overflowed->store(true,
                                                    std::memory_order_relaxed);
                                  return false;
                                }
                                return true;
                              },
                              entry_count, overflowed);

                      unzip::UnzipListenerCallback listener_cb =
                          base::BindRepeating(
                              [](std::shared_ptr<std::atomic<uint64_t>>
                                     extracted_bytes,
                                 std::shared_ptr<std::atomic<bool>> overflowed,
                                 std::shared_ptr<base::OnceClosure>
                                     cancel_holder,
                                 uint64_t bytes) {
                                if (extracted_bytes->fetch_add(
                                        bytes, std::memory_order_relaxed) +
                                        bytes >
                                    kMaxCrxExtractedBytes) {
                                  overflowed->store(true,
                                                    std::memory_order_relaxed);
                                  if (cancel_holder && *cancel_holder)
                                    std::move(*cancel_holder).Run();
                                }
                              },
                              extracted_bytes, overflowed, cancel_holder);

                      const base::FilePath snapshot_path_copy =
                          snapshot.snapshot_path;
                      const base::FilePath unpacked_dir_copy =
                          snapshot.unpacked_dir;

                      auto unzip_done = base::BindPostTask(
                          content::GetUIThreadTaskRunner({}),
                          base::BindOnce(
                              [](base::WeakPtr<ElectronExtensionLoader>
                                     inner_loader,
                                 const base::FilePath& extensions_root,
                                 base::OnceCallback<void(
                                     const Extension*, const std::string&)> cb,
                                 CrxSnapshotVerifyResult snapshot,
                                 std::shared_ptr<std::atomic<bool>> overflowed,
                                 bool unzip_ok) {
                                const bool did_overflow =
                                    overflowed->load(std::memory_order_relaxed);
                                if (!inner_loader) {
                                  GetExtensionFileTaskRunner()->PostTask(
                                      FROM_HERE,
                                      base::BindOnce(&DeleteDirQuietly,
                                                     snapshot.staging_dir));
                                  std::move(cb).Run(
                                      nullptr, "Extension loader shut down");
                                  return;
                                }
                                if (!unzip_ok || did_overflow) {
                                  GetExtensionFileTaskRunner()->PostTask(
                                      FROM_HERE,
                                      base::BindOnce(&DeleteDirQuietly,
                                                     snapshot.staging_dir));
                                  inner_loader->FinishExtensionLoad(
                                      std::move(cb),
                                      std::make_pair(
                                          nullptr,
                                          did_overflow
                                              ? "CRX archive exceeded "
                                                "extraction limits"
                                              : "Failed to extract CRX "
                                                "archive"));
                                  return;
                                }

                                auto client =
                                    base::MakeRefCounted<CrxUnpackerClient>(
                                        inner_loader, extensions_root,
                                        snapshot.staging_dir, std::move(cb));
                                auto unpacker =
                                    base::MakeRefCounted<SandboxedUnpacker>(
                                        mojom::ManifestLocation::kInternal,
                                        Extension::NO_FLAGS, extensions_root,
                                        GetExtensionFileTaskRunner(),
                                        client.get());
                                GetExtensionFileTaskRunner()->PostTask(
                                    FROM_HERE,
                                    base::BindOnce(
                                        [](CrxSnapshotVerifyResult snap,
                                           scoped_refptr<CrxUnpackerClient>
                                               client,
                                           scoped_refptr<SandboxedUnpacker>
                                               unpacker) {
                                          base::DeleteFile(snap.snapshot_path);
                                          if (ContainsSymlink(
                                                  snap.unpacked_dir)) {
                                            client->ReportPrecheckError(
                                                "Packed CRX archives must not "
                                                "contain symlinks");
                                            return;
                                          }
                                          unpacker->StartWithDirectory(
                                              snap.crx_id, snap.public_key,
                                              snap.unpacked_dir);
                                        },
                                        std::move(snapshot), std::move(client),
                                        std::move(unpacker)));
                              },
                              weak_loader, extensions_root, std::move(cb),
                              std::move(snapshot), overflowed));

                      GetExtensionFileTaskRunner()->PostTask(
                          FROM_HERE,
                          base::BindOnce(
                              [](base::FilePath snapshot_path,
                                 base::FilePath unpacked_dir,
                                 unzip::UnzipFilterCallback filter_cb,
                                 unzip::UnzipListenerCallback listener_cb,
                                 unzip::UnzipCallback done_cb,
                                 std::shared_ptr<base::OnceClosure>
                                     cancel_holder) {
                                *cancel_holder = unzip::Unzip(
                                    unzip::LaunchUnzipper(), snapshot_path,
                                    unpacked_dir,
                                    unzip::mojom::UnzipOptions::New(),
                                    std::move(filter_cb),
                                    std::move(listener_cb), std::move(done_cb));
                              },
                              snapshot_path_copy, unpacked_dir_copy,
                              std::move(filter_cb), std::move(listener_cb),
                              std::move(unzip_done), cancel_holder));
                    },
                    weak_self, extensions_root, std::move(cb),
                    std::move(verified)));

            GetExtensionFileTaskRunner()->PostTask(
                FROM_HERE,
                base::BindOnce(&unzip::GetExtractedInfo,
                               unzip::LaunchUnzipper(), snapshot_path_for_info,
                               std::move(info_cb)));
          },
          weak_factory_.GetWeakPtr(), extensions_root, std::move(cb)));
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
  FinishExtensionLoadWithRulesets(std::move(cb), std::move(result), {});
}

void ElectronExtensionLoader::FinishExtensionLoadWithRulesets(
    base::OnceCallback<void(const Extension*, const std::string&)> cb,
    std::pair<scoped_refptr<const Extension>, std::string> result,
    base::DictValue ruleset_install_prefs) {
  scoped_refptr<const Extension> extension = result.first;
  base::OnceClosure add_extension =
      base::BindOnce(&ElectronExtensionLoader::AddLoadedExtension,
                     weak_factory_.GetWeakPtr(), std::move(cb), extension,
                     result.second, std::move(ruleset_install_prefs));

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
    const std::string& error_or_warnings,
    base::DictValue ruleset_install_prefs) {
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
          FROM_HERE, base::BindOnce(&DeleteCrxDirectoryAndPruneParent,
                                    extension->path(), crx_root));
    }
    std::move(cb).Run(nullptr, "Extension was removed during load");
    return;
  }
  if (extension) {
    ExtensionPrefs* extension_prefs = ExtensionPrefs::Get(browser_context_);

    if (extension->location() == mojom::ManifestLocation::kInternal) {
      extension_prefs->OnExtensionInstalled(
          extension.get(), /*initial_disable_reasons=*/{},
          syncer::StringOrdinal(), kInstallFlagNone,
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
