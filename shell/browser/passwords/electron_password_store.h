// Copyright (c) 2026 Cherry Studio.
// Use of this source code is governed by the MIT license that can be
// found in the LICENSE file.

#ifndef ELECTRON_SHELL_BROWSER_PASSWORDS_ELECTRON_PASSWORD_STORE_H_
#define ELECTRON_SHELL_BROWSER_PASSWORDS_ELECTRON_PASSWORD_STORE_H_

#include <memory>
#include <optional>
#include <set>
#include <string>
#include <vector>

#include "base/containers/unique_ptr_adapters.h"
#include "base/files/file_path.h"
#include "base/functional/callback.h"
#include "base/memory/raw_ptr.h"
#include "base/memory/scoped_refptr.h"
#include "base/memory/weak_ptr.h"
#include "base/no_destructor.h"
#include "base/types/expected.h"
#include "components/keyed_service/content/browser_context_keyed_service_factory.h"
#include "components/keyed_service/core/keyed_service.h"
#include "electron/buildflags/buildflags.h"
#include "url/origin.h"

#if BUILDFLAG(ENABLE_CHERRY_BROWSER_APIS)
#include "components/password_manager/core/browser/password_store/password_store.h"
#include "components/password_manager/core/browser/password_store/password_store_backend_error.h"
#include "components/password_manager/core/browser/password_store/password_store_interface.h"
#endif  // BUILDFLAG(ENABLE_CHERRY_BROWSER_APIS)

class PrefService;

namespace content {
class BrowserContext;
}  // namespace content

namespace electron::passwords {

struct CredentialSummary {
  CredentialSummary();
  CredentialSummary(const CredentialSummary&);
  CredentialSummary(CredentialSummary&&);
  CredentialSummary& operator=(const CredentialSummary&);
  CredentialSummary& operator=(CredentialSummary&&);
  ~CredentialSummary();

  std::string id;
  std::string origin;
  std::string username;
  std::string display_name;
  double created_at = 0.0;
  std::optional<double> last_used_at;
  bool blocked_by_user = false;
};

struct CredentialSecret {
  CredentialSecret();
  CredentialSecret(const CredentialSecret&);
  CredentialSecret(CredentialSecret&&);
  CredentialSecret& operator=(const CredentialSecret&);
  CredentialSecret& operator=(CredentialSecret&&);
  ~CredentialSecret();

  CredentialSummary summary;
  std::string password;
};

struct PasswordImportEntry {
  std::string origin;
  std::string username;
  std::string password;
  std::string display_name;
};

struct PasswordImportResult {
  int imported = 0;
  int skipped = 0;
};

enum class RemoveResult { kRemoved, kNotFound, kError };

// Per-BrowserContext credential service backed by Chromium's PasswordStore,
// PasswordStoreBuiltInBackend, LoginDatabase, and OSCryptAsync.
class ElectronPasswordStore final
    : public KeyedService
#if BUILDFLAG(ENABLE_CHERRY_BROWSER_APIS)
    ,
      public password_manager::PasswordStoreInterface::Observer
#endif
{
 public:
  static ElectronPasswordStore* Get(content::BrowserContext* context);
  static ElectronPasswordStore* FromBrowserContextIfExists(
      content::BrowserContext* context);

  explicit ElectronPasswordStore(content::BrowserContext* context);
  ~ElectronPasswordStore() override;

  ElectronPasswordStore(const ElectronPasswordStore&) = delete;
  ElectronPasswordStore& operator=(const ElectronPasswordStore&) = delete;

  // KeyedService:
  void Shutdown() override;

  void Enable();
  bool IsEnabled() const { return enabled_; }

#if BUILDFLAG(ENABLE_CHERRY_BROWSER_APIS)
  password_manager::PasswordStoreInterface* password_store() const {
    return store_.get();
  }
#endif  // BUILDFLAG(ENABLE_CHERRY_BROWSER_APIS)

  static std::string NormalizeOrigin(const std::string& raw);
  static bool IsSecureAutofillOrigin(const std::string& normalized_origin);
  static std::string GeneratePassword(int length);

  // Synchronous lookup against cached state for fast autofill gating.
  bool IsOriginBlocked(const std::string& origin) const;

  void ListSummaries(
      std::optional<std::string> origin_filter,
      base::OnceCallback<void(base::expected<std::vector<CredentialSummary>,
                                             std::string>)> callback);

  void GetSecret(
      const std::string& id,
      base::OnceCallback<void(std::optional<CredentialSecret>)> callback);

  void Save(const std::string& origin,
            const std::string& username,
            const std::string& password,
            const std::string& display_name,
            base::OnceCallback<void(std::optional<CredentialSummary>,
                                    std::string)> callback);

  void MarkNeverForOrigin(const std::string& origin,
                          base::OnceCallback<void(bool)> callback);

  void Remove(const std::string& id,
              base::OnceCallback<void(RemoveResult)> callback);

  void ImportEntries(std::vector<PasswordImportEntry> entries,
                     base::OnceCallback<void(PasswordImportResult)> callback);

  void MarkUsed(const std::string& id);

  void ClearAll(base::OnceCallback<void(bool ok)> callback);
  void ClearOrigins(const std::vector<url::Origin>& origins,
                    base::OnceCallback<void(bool ok)> callback);
  void ClearExceptOrigins(const std::vector<url::Origin>& excluded_origins,
                          base::OnceCallback<void(bool ok)> callback);

  base::WeakPtr<ElectronPasswordStore> GetWeakPtr() {
    return weak_factory_.GetWeakPtr();
  }

#if BUILDFLAG(ENABLE_CHERRY_BROWSER_APIS)
  // password_manager::PasswordStoreInterface::Observer:
  void OnLoginsChanged(
      password_manager::PasswordStoreInterface* store,
      const password_manager::PasswordStoreChangeList& changes) override;
  void OnLoginsRetained(password_manager::PasswordStoreInterface* store,
                        const std::vector<password_manager::StoredCredential>&
                            retained_credentials) override;
#endif  // BUILDFLAG(ENABLE_CHERRY_BROWSER_APIS)

 private:
#if BUILDFLAG(ENABLE_CHERRY_BROWSER_APIS)
  class OneShotConsumer;
  enum class ClearStoreStatus { kReady, kNothingToClear, kError };
  using FetchResult =
      base::expected<std::vector<password_manager::StoredCredential>,
                     password_manager::PasswordStoreBackendError>;
  using FetchCallback = base::OnceCallback<void(FetchResult)>;

  void EnsureInitialized();
  void EnsureStoreForClearIfPresent(
      base::OnceCallback<void(ClearStoreStatus)> callback);
  void ClearByOriginFilter(std::set<std::string> origins,
                           bool invert_match,
                           base::OnceCallback<void(bool ok)> callback);
  void FetchAllLogins(FetchCallback callback);
  void OnConsumerDone(OneShotConsumer* consumer);
  void OnBlockedOriginsRefreshed(FetchResult result_or_error);
  void RefreshBlockedOrigins(
      const std::vector<password_manager::StoredCredential>& credentials);
#endif  // BUILDFLAG(ENABLE_CHERRY_BROWSER_APIS)

  bool enabled_ = false;
  bool init_started_ = false;
  bool blocked_origins_refresh_pending_ = false;
  bool blocked_origins_refresh_dirty_ = false;
  base::FilePath context_path_;
  raw_ptr<PrefService> prefs_ = nullptr;
  std::set<std::string> blocked_origins_;

#if BUILDFLAG(ENABLE_CHERRY_BROWSER_APIS)
  scoped_refptr<password_manager::PasswordStore> store_;
  std::set<std::unique_ptr<OneShotConsumer>, base::UniquePtrComparator>
      pending_consumers_;
#endif  // BUILDFLAG(ENABLE_CHERRY_BROWSER_APIS)

  base::WeakPtrFactory<ElectronPasswordStore> weak_factory_{this};
};

class ElectronPasswordStoreFactory final
    : public BrowserContextKeyedServiceFactory {
 public:
  static ElectronPasswordStore* GetForBrowserContext(
      content::BrowserContext* context,
      bool create);
  static ElectronPasswordStoreFactory* GetInstance();

  ElectronPasswordStoreFactory(const ElectronPasswordStoreFactory&) = delete;
  ElectronPasswordStoreFactory& operator=(const ElectronPasswordStoreFactory&) =
      delete;

 private:
  friend class base::NoDestructor<ElectronPasswordStoreFactory>;
  ElectronPasswordStoreFactory();
  ~ElectronPasswordStoreFactory() override;

  std::unique_ptr<KeyedService> BuildServiceInstanceForBrowserContext(
      content::BrowserContext* context) const override;
  content::BrowserContext* GetBrowserContextToUse(
      content::BrowserContext* context) const override;
};

}  // namespace electron::passwords

#endif  // ELECTRON_SHELL_BROWSER_PASSWORDS_ELECTRON_PASSWORD_STORE_H_
