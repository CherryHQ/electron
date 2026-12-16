// Copyright (c) 2026 Cherry Studio.
// Use of this source code is governed by the MIT license that can be
// found in the LICENSE file.

#include "shell/browser/passwords/electron_password_store.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <memory>
#include <set>
#include <string>
#include <string_view>
#include <utility>

#include "base/files/file_util.h"
#include "base/functional/bind.h"
#include "base/location.h"
#include "base/logging.h"
#include "base/strings/string_number_conversions.h"
#include "base/strings/string_util.h"
#include "base/strings/utf_string_conversions.h"
#include "base/task/thread_pool.h"
#include "base/time/time.h"
#include "chrome/browser/browser_process.h"
#include "components/keyed_service/content/browser_context_dependency_manager.h"
#include "components/os_crypt/async/browser/os_crypt_async.h"
#include "components/sync/model/wipe_model_upon_sync_disabled_behavior.h"
#include "content/public/browser/browser_context.h"
#include "crypto/random.h"
#include "services/network/public/cpp/is_potentially_trustworthy.h"
#include "shell/browser/electron_browser_context.h"
#include "url/gurl.h"
#include "url/origin.h"

#if BUILDFLAG(ENABLE_CHERRY_BROWSER_APIS)
#include "components/password_manager/core/browser/affiliation/affiliated_match_helper.h"
#include "components/password_manager/core/browser/password_form.h"
#include "components/password_manager/core/browser/password_store/login_database.h"
#include "components/password_manager/core/browser/password_store/password_form_converters.h"
#include "components/password_manager/core/browser/password_store/password_store_backend_error.h"
#include "components/password_manager/core/browser/password_store/password_store_built_in_backend.h"
#include "components/password_manager/core/browser/password_store/password_store_consumer.h"
#include "components/password_manager/core/browser/password_store/stored_credential.h"
#include "components/password_manager/core/browser/password_string.h"
#endif  // BUILDFLAG(ENABLE_CHERRY_BROWSER_APIS)

namespace electron::passwords {

namespace {

const char kLoginDataFileName[] = "Login Data";

uint32_t RandomIndex(size_t bound) {
  if (bound <= 1)
    return 0;
  auto bytes = crypto::RandBytesAsArray<4>();
  uint32_t val = static_cast<uint32_t>(bytes.at(0)) |
                 (static_cast<uint32_t>(bytes.at(1)) << 8) |
                 (static_cast<uint32_t>(bytes.at(2)) << 16) |
                 (static_cast<uint32_t>(bytes.at(3)) << 24);
  return val % static_cast<uint32_t>(bound);
}

char PickChar(std::string_view alphabet) {
  return alphabet.at(RandomIndex(alphabet.size()));
}

#if BUILDFLAG(ENABLE_CHERRY_BROWSER_APIS)
std::string CredOrigin(const password_manager::StoredCredential& cred) {
  std::string raw = cred.url.is_valid() ? cred.url.spec() : cred.signon_realm;
  return ElectronPasswordStore::NormalizeOrigin(raw);
}

std::string CredId(const password_manager::StoredCredential& cred) {
  if (!cred.primary_key.has_value())
    return std::string();
  return base::NumberToString(cred.primary_key->value());
}

CredentialSummary ToSummary(const password_manager::StoredCredential& cred) {
  CredentialSummary summary;
  summary.id = CredId(cred);
  summary.origin = CredOrigin(cred);
  summary.username = base::UTF16ToUTF8(cred.username_value);
  summary.display_name = base::UTF16ToUTF8(cred.display_name);
  summary.created_at = cred.date_created.InMillisecondsFSinceUnixEpoch();
  if (!cred.date_last_used.is_null()) {
    summary.last_used_at = cred.date_last_used.InMillisecondsFSinceUnixEpoch();
  }
  summary.blocked_by_user = cred.blocked_by_user;
  return summary;
}

password_manager::StoredCredential MakeCredential(
    const std::string& norm_origin,
    const std::string& username,
    const std::string& password,
    const std::string& display_name,
    base::Time now,
    bool blocked_by_user) {
  password_manager::StoredCredential cred;
  cred.scheme = password_manager::PasswordForm::Scheme::kHtml;
  cred.signon_realm = norm_origin + "/";
  cred.url = GURL(norm_origin + "/");
  cred.username_value = base::UTF8ToUTF16(username);
  cred.password_value =
      password_manager::PasswordString(base::UTF8ToUTF16(password));
  cred.display_name = base::UTF8ToUTF16(display_name);
  cred.date_created = now;
  cred.date_received = now;
  cred.date_password_modified = now;
  cred.blocked_by_user = blocked_by_user;
  cred.type = password_manager::PasswordForm::Type::kFormSubmission;
  cred.in_store = password_manager::PasswordForm::Store::kProfileStore;
  return cred;
}
#endif  // BUILDFLAG(ENABLE_CHERRY_BROWSER_APIS)

}  // namespace

#if BUILDFLAG(ENABLE_CHERRY_BROWSER_APIS)
class ElectronPasswordStore::OneShotConsumer final
    : public password_manager::PasswordStoreConsumer {
 public:
  OneShotConsumer(ElectronPasswordStore* owner, FetchCallback callback)
      : owner_(owner->GetWeakPtr()), callback_(std::move(callback)) {}
  ~OneShotConsumer() override = default;

  base::WeakPtr<OneShotConsumer> GetWeakPtr() {
    return weak_factory_.GetWeakPtr();
  }

  void CancelForShutdown() {
    weak_factory_.InvalidateWeakPtrs();
    auto cb = std::move(callback_);
    if (cb) {
      std::move(cb).Run(
          base::unexpected(password_manager::PasswordStoreBackendError(
              password_manager::PasswordStoreBackendErrorType::
                  kUncategorized)));
    }
  }

  void OnGetPasswordStoreResultsOrErrorFrom(
      password_manager::PasswordStoreInterface* store,
      base::expected<std::vector<password_manager::StoredCredential>,
                     password_manager::PasswordStoreBackendError>
          results_or_error) override {
    auto cb = std::move(callback_);
    if (owner_) {
      if (results_or_error.has_value()) {
        owner_->RefreshBlockedOrigins(results_or_error.value());
      }
      if (cb)
        std::move(cb).Run(std::move(results_or_error));
      // Deletes `this` on the owner; keep as the last statement.
      owner_->OnConsumerDone(this);
      return;
    }
    if (cb)
      std::move(cb).Run(std::move(results_or_error));
  }

 private:
  base::WeakPtr<ElectronPasswordStore> owner_;
  FetchCallback callback_;
  base::WeakPtrFactory<OneShotConsumer> weak_factory_{this};
};
#endif  // BUILDFLAG(ENABLE_CHERRY_BROWSER_APIS)

CredentialSummary::CredentialSummary() = default;
CredentialSummary::CredentialSummary(const CredentialSummary&) = default;
CredentialSummary::CredentialSummary(CredentialSummary&&) = default;
CredentialSummary& CredentialSummary::operator=(const CredentialSummary&) =
    default;
CredentialSummary& CredentialSummary::operator=(CredentialSummary&&) = default;
CredentialSummary::~CredentialSummary() = default;

CredentialSecret::CredentialSecret() = default;
CredentialSecret::CredentialSecret(const CredentialSecret&) = default;
CredentialSecret::CredentialSecret(CredentialSecret&&) = default;
CredentialSecret& CredentialSecret::operator=(const CredentialSecret&) =
    default;
CredentialSecret& CredentialSecret::operator=(CredentialSecret&&) = default;
CredentialSecret::~CredentialSecret() = default;

// static
ElectronPasswordStore* ElectronPasswordStore::Get(
    content::BrowserContext* context) {
  return ElectronPasswordStoreFactory::GetForBrowserContext(context,
                                                            /*create=*/true);
}

// static
ElectronPasswordStore* ElectronPasswordStore::FromBrowserContextIfExists(
    content::BrowserContext* context) {
  return ElectronPasswordStoreFactory::GetForBrowserContext(context,
                                                            /*create=*/false);
}

ElectronPasswordStore::ElectronPasswordStore(content::BrowserContext* context)
    : context_path_(context ? context->GetPath() : base::FilePath()),
      prefs_(context ? static_cast<ElectronBrowserContext*>(context)->prefs()
                     : nullptr) {}

ElectronPasswordStore::~ElectronPasswordStore() {
#if BUILDFLAG(ENABLE_CHERRY_BROWSER_APIS)
  Shutdown();
#endif
}

void ElectronPasswordStore::Shutdown() {
  prefs_ = nullptr;
#if BUILDFLAG(ENABLE_CHERRY_BROWSER_APIS)
  blocked_origins_refresh_pending_ = false;
  blocked_origins_refresh_dirty_ = false;
  if (store_) {
    store_->RemoveObserver(this);
    store_->ShutdownOnUIThread();
    store_.reset();
  }
  weak_factory_.InvalidateWeakPtrs();
  auto pending = std::move(pending_consumers_);
  pending_consumers_.clear();
  for (const auto& consumer : pending) {
    consumer->CancelForShutdown();
  }
#endif
}

void ElectronPasswordStore::Enable() {
  enabled_ = true;
#if BUILDFLAG(ENABLE_CHERRY_BROWSER_APIS)
  EnsureInitialized();
#endif
}

// static
std::string ElectronPasswordStore::NormalizeOrigin(const std::string& raw) {
  if (raw.empty())
    return {};
  GURL gurl(raw);
  if (!gurl.is_valid() || !gurl.SchemeIsHTTPOrHTTPS())
    return {};
  url::Origin origin = url::Origin::Create(gurl);
  if (origin.opaque())
    return {};
  return origin.Serialize();
}

// static
bool ElectronPasswordStore::IsSecureAutofillOrigin(
    const std::string& normalized_origin) {
  if (normalized_origin.empty())
    return false;
  GURL gurl(normalized_origin);
  if (!gurl.is_valid() || !gurl.SchemeIsHTTPOrHTTPS())
    return false;
  if (gurl.SchemeIsCryptographic())
    return true;
  return network::IsUrlPotentiallyTrustworthy(gurl);
}

// static
std::string ElectronPasswordStore::GeneratePassword(int length) {
  static constexpr std::string_view kUpper = "ABCDEFGHJKLMNPQRSTUVWXYZ";
  static constexpr std::string_view kLower = "abcdefghijkmnopqrstuvwxyz";
  static constexpr std::string_view kDigits = "23456789";
  static constexpr std::string_view kSymbols = "!@#$%^&*()-_=+[]{}";
  static constexpr std::string_view kAll =
      "ABCDEFGHJKLMNPQRSTUVWXYZabcdefghijkmnopqrstuvwxyz23456789!@#$%^&*()-_"
      "=+[]{}";

  const size_t target_len = static_cast<size_t>(std::clamp(length, 12, 64));
  std::string out;
  out.reserve(target_len);
  out.push_back(PickChar(kUpper));
  out.push_back(PickChar(kLower));
  out.push_back(PickChar(kDigits));
  out.push_back(PickChar(kSymbols));
  while (out.size() < target_len) {
    out.push_back(PickChar(kAll));
  }
  for (size_t i = out.size(); i > 1; --i) {
    const size_t j = RandomIndex(i);
    std::swap(out.at(i - 1), out.at(j));
  }
  return out;
}

bool ElectronPasswordStore::IsOriginBlocked(const std::string& origin) const {
  const std::string normalized = NormalizeOrigin(origin);
  if (normalized.empty())
    return false;
  return blocked_origins_.contains(normalized);
}

#if BUILDFLAG(ENABLE_CHERRY_BROWSER_APIS)

void ElectronPasswordStore::EnsureInitialized() {
  if (init_started_)
    return;
  init_started_ = true;

  if (context_path_.empty() || !g_browser_process ||
      !g_browser_process->os_crypt_async()) {
    return;
  }

  auto login_db = std::make_unique<password_manager::LoginDatabase>(
      context_path_.AppendASCII(kLoginDataFileName),
      password_manager::IsAccountStore(false));
  auto backend =
      std::make_unique<password_manager::PasswordStoreBuiltInBackend>(
          std::move(login_db),
          syncer::WipeModelUponSyncDisabledBehavior::kNever, prefs_,
          g_browser_process->os_crypt_async(),
          /*affiliated_match_helper=*/nullptr);
  store_ =
      base::MakeRefCounted<password_manager::PasswordStore>(std::move(backend));
  store_->AddObserver(this);
  store_->Init();
  FetchAllLogins(base::DoNothing());
}

void ElectronPasswordStore::FetchAllLogins(FetchCallback callback) {
  EnsureInitialized();
  if (!store_) {
    if (callback) {
      std::move(callback).Run(
          base::unexpected(password_manager::PasswordStoreBackendError(
              password_manager::PasswordStoreBackendErrorType::
                  kUncategorized)));
    }
    return;
  }
  auto consumer = std::make_unique<OneShotConsumer>(this, std::move(callback));
  auto* raw = consumer.get();
  pending_consumers_.insert(std::move(consumer));
  store_->GetAllLogins(raw->GetWeakPtr());
}

void ElectronPasswordStore::OnConsumerDone(OneShotConsumer* consumer) {
  auto it = pending_consumers_.find(consumer);
  if (it != pending_consumers_.end())
    pending_consumers_.erase(it);
}

void ElectronPasswordStore::RefreshBlockedOrigins(
    const std::vector<password_manager::StoredCredential>& credentials) {
  std::set<std::string> blocked;
  for (const auto& cred : credentials) {
    if (cred.blocked_by_user) {
      std::string origin = CredOrigin(cred);
      if (!origin.empty())
        blocked.insert(std::move(origin));
    }
  }
  blocked_origins_ = std::move(blocked);
}

void ElectronPasswordStore::OnLoginsChanged(
    password_manager::PasswordStoreInterface* store,
    const password_manager::PasswordStoreChangeList& changes) {
  const bool any_blocked_change = std::any_of(
      changes.begin(), changes.end(),
      [](const auto& change) { return change.credential().blocked_by_user; });
  if (!any_blocked_change)
    return;
  if (blocked_origins_refresh_pending_) {
    blocked_origins_refresh_dirty_ = true;
    return;
  }
  blocked_origins_refresh_pending_ = true;
  blocked_origins_refresh_dirty_ = false;
  FetchAllLogins(
      base::BindOnce(&ElectronPasswordStore::OnBlockedOriginsRefreshed,
                     weak_factory_.GetWeakPtr()));
}

void ElectronPasswordStore::OnBlockedOriginsRefreshed(
    FetchResult /*result_or_error*/) {
  blocked_origins_refresh_pending_ = false;
  if (blocked_origins_refresh_dirty_) {
    blocked_origins_refresh_dirty_ = false;
    blocked_origins_refresh_pending_ = true;
    FetchAllLogins(
        base::BindOnce(&ElectronPasswordStore::OnBlockedOriginsRefreshed,
                       weak_factory_.GetWeakPtr()));
  }
}

void ElectronPasswordStore::OnLoginsRetained(
    password_manager::PasswordStoreInterface* store,
    const std::vector<password_manager::StoredCredential>&
        retained_credentials) {
  RefreshBlockedOrigins(retained_credentials);
}

void ElectronPasswordStore::ListSummaries(
    std::optional<std::string> origin_filter,
    base::OnceCallback<void(base::expected<std::vector<CredentialSummary>,
                                           std::string>)> callback) {
  std::string normalized_filter;
  if (origin_filter) {
    normalized_filter = NormalizeOrigin(*origin_filter);
    if (normalized_filter.empty()) {
      std::move(callback).Run(std::vector<CredentialSummary>{});
      return;
    }
  }

  FetchAllLogins(base::BindOnce(
      [](std::string filter,
         base::OnceCallback<void(
             base::expected<std::vector<CredentialSummary>, std::string>)> cb,
         FetchResult result_or_error) {
        if (!result_or_error.has_value()) {
          std::move(cb).Run(base::unexpected("Failed to list saved passwords"));
          return;
        }
        std::vector<CredentialSummary> result;
        const auto& creds = result_or_error.value();
        result.reserve(creds.size());
        for (const auto& cred : creds) {
          CredentialSummary summary = ToSummary(cred);
          if (summary.id.empty() || summary.origin.empty())
            continue;
          if (!filter.empty() && summary.origin != filter)
            continue;
          result.push_back(std::move(summary));
        }
        std::move(cb).Run(std::move(result));
      },
      std::move(normalized_filter), std::move(callback)));
}

void ElectronPasswordStore::GetSecret(
    const std::string& id,
    base::OnceCallback<void(std::optional<CredentialSecret>)> callback) {
  if (id.empty()) {
    std::move(callback).Run(std::nullopt);
    return;
  }

  FetchAllLogins(base::BindOnce(
      [](std::string target_id,
         base::OnceCallback<void(std::optional<CredentialSecret>)> cb,
         FetchResult result_or_error) {
        if (!result_or_error.has_value()) {
          std::move(cb).Run(std::nullopt);
          return;
        }
        for (const auto& cred : result_or_error.value()) {
          if (CredId(cred) != target_id)
            continue;
          if (cred.blocked_by_user || cred.password_value.value().empty()) {
            std::move(cb).Run(std::nullopt);
            return;
          }
          CredentialSecret secret;
          secret.summary = ToSummary(cred);
          secret.password = base::UTF16ToUTF8(cred.password_value.value());
          std::move(cb).Run(std::move(secret));
          return;
        }
        std::move(cb).Run(std::nullopt);
      },
      id, std::move(callback)));
}

void ElectronPasswordStore::Save(
    const std::string& origin,
    const std::string& username,
    const std::string& password,
    const std::string& display_name,
    base::OnceCallback<void(std::optional<CredentialSummary>, std::string)>
        callback) {
  const std::string norm_origin = NormalizeOrigin(origin);
  if (norm_origin.empty()) {
    std::move(callback).Run(std::nullopt,
                            "Origin must be a valid http/https URL");
    return;
  }
  if (password.empty()) {
    std::move(callback).Run(std::nullopt, "Password cannot be empty");
    return;
  }

  FetchAllLogins(base::BindOnce(
      [](base::WeakPtr<ElectronPasswordStore> self, std::string norm_origin,
         std::string user, std::string pass, std::string display,
         base::OnceCallback<void(std::optional<CredentialSummary>, std::string)>
             cb,
         FetchResult result_or_error) {
        if (!self || !self->store_ || !result_or_error.has_value()) {
          std::move(cb).Run(std::nullopt, "Password store unavailable");
          return;
        }
        const auto& creds = result_or_error.value();

        // Remove any previous "never for this site" sentinel for this origin.
        for (const auto& cred : creds) {
          if (cred.blocked_by_user && CredOrigin(cred) == norm_origin) {
            self->store_->RemoveLogin(
                FROM_HERE, password_manager::CloneStoredCredential(cred));
          }
        }

        const base::Time now = base::Time::Now();
        auto verify_saved =
            [](base::WeakPtr<ElectronPasswordStore> inner_self,
               std::string target_origin, std::string target_user,
               std::string expected_pass, std::string expected_display,
               base::OnceCallback<void(std::optional<CredentialSummary>,
                                       std::string)> done) {
              if (!inner_self) {
                std::move(done).Run(std::nullopt, "Password store unavailable");
                return;
              }
              inner_self->FetchAllLogins(base::BindOnce(
                  [](std::string origin, std::string user, std::string pass,
                     std::string display,
                     base::OnceCallback<void(std::optional<CredentialSummary>,
                                             std::string)> final_cb,
                     FetchResult latest_or_error) {
                    if (!latest_or_error.has_value()) {
                      std::move(final_cb).Run(std::nullopt, "Failed to save");
                      return;
                    }
                    std::optional<CredentialSummary> matched;
                    for (const auto& c : latest_or_error.value()) {
                      if (!c.blocked_by_user && CredOrigin(c) == origin &&
                          base::UTF16ToUTF8(c.username_value) == user &&
                          base::UTF16ToUTF8(c.password_value.value()) == pass &&
                          (display.empty() ||
                           base::UTF16ToUTF8(c.display_name) == display)) {
                        matched = ToSummary(c);
                      }
                    }
                    if (!matched) {
                      std::move(final_cb).Run(std::nullopt, "Failed to save");
                      return;
                    }
                    std::move(final_cb).Run(std::move(matched), std::string());
                  },
                  std::move(target_origin), std::move(target_user),
                  std::move(expected_pass), std::move(expected_display),
                  std::move(done)));
            };

        for (const auto& cred : creds) {
          if (!cred.blocked_by_user && CredOrigin(cred) == norm_origin &&
              base::UTF16ToUTF8(cred.username_value) == user) {
            password_manager::StoredCredential updated =
                password_manager::CloneStoredCredential(cred);
            updated.password_value =
                password_manager::PasswordString(base::UTF8ToUTF16(pass));
            if (!display.empty())
              updated.display_name = base::UTF8ToUTF16(display);
            updated.date_last_used = now;
            updated.date_password_modified = now;
            self->store_->UpdateLogin(
                std::move(updated),
                base::BindOnce(verify_saved, self, norm_origin, user, pass,
                               display, std::move(cb)));
            return;
          }
        }

        password_manager::StoredCredential created =
            MakeCredential(norm_origin, user, pass, display, now,
                           /*blocked_by_user=*/false);
        self->store_->AddLogin(
            std::move(created),
            base::BindOnce(verify_saved, self, norm_origin, user, pass, display,
                           std::move(cb)));
      },
      weak_factory_.GetWeakPtr(), norm_origin, username, password, display_name,
      std::move(callback)));
}

void ElectronPasswordStore::MarkNeverForOrigin(
    const std::string& origin,
    base::OnceCallback<void(bool)> callback) {
  const std::string norm_origin = NormalizeOrigin(origin);
  if (norm_origin.empty()) {
    std::move(callback).Run(false);
    return;
  }

  FetchAllLogins(base::BindOnce(
      [](base::WeakPtr<ElectronPasswordStore> self, std::string norm_origin,
         base::OnceCallback<void(bool)> cb, FetchResult result_or_error) {
        if (!self || !self->store_ || !result_or_error.has_value()) {
          std::move(cb).Run(false);
          return;
        }
        for (const auto& cred : result_or_error.value()) {
          if (cred.blocked_by_user && CredOrigin(cred) == norm_origin) {
            self->blocked_origins_.insert(norm_origin);
            std::move(cb).Run(true);
            return;
          }
        }
        password_manager::StoredCredential sentinel = MakeCredential(
            norm_origin, /*username=*/std::string(), /*password=*/std::string(),
            /*display_name=*/std::string(), base::Time::Now(),
            /*blocked_by_user=*/true);
        self->store_->AddLogin(
            std::move(sentinel),
            base::BindOnce(
                [](base::WeakPtr<ElectronPasswordStore> self_weak,
                   std::string origin_key,
                   base::OnceCallback<void(bool)> done) {
                  if (!self_weak || !self_weak->store_) {
                    std::move(done).Run(false);
                    return;
                  }
                  self_weak->FetchAllLogins(base::BindOnce(
                      [](base::WeakPtr<ElectronPasswordStore> store_weak,
                         std::string expected_origin,
                         base::OnceCallback<void(bool)> finish,
                         FetchResult verify_or_error) {
                        if (!store_weak || !verify_or_error.has_value()) {
                          std::move(finish).Run(false);
                          return;
                        }
                        const bool persisted = std::any_of(
                            verify_or_error.value().begin(),
                            verify_or_error.value().end(),
                            [&](const auto& cred) {
                              return cred.blocked_by_user &&
                                     CredOrigin(cred) == expected_origin;
                            });
                        if (persisted)
                          store_weak->blocked_origins_.insert(expected_origin);
                        std::move(finish).Run(persisted);
                      },
                      self_weak, origin_key, std::move(done)));
                },
                self, norm_origin, std::move(cb)));
      },
      weak_factory_.GetWeakPtr(), norm_origin, std::move(callback)));
}

void ElectronPasswordStore::Remove(
    const std::string& id,
    base::OnceCallback<void(RemoveResult)> callback) {
  if (id.empty()) {
    std::move(callback).Run(RemoveResult::kNotFound);
    return;
  }

  FetchAllLogins(base::BindOnce(
      [](base::WeakPtr<ElectronPasswordStore> self, std::string target_id,
         base::OnceCallback<void(RemoveResult)> cb,
         FetchResult result_or_error) {
        if (!self || !self->store_ || !result_or_error.has_value()) {
          std::move(cb).Run(RemoveResult::kError);
          return;
        }
        for (const auto& cred : result_or_error.value()) {
          if (CredId(cred) == target_id) {
            self->store_->RemoveLogin(
                FROM_HERE, password_manager::CloneStoredCredential(cred));
            // Fence behind the FIFO backend sequence and confirm deletion.
            self->FetchAllLogins(base::BindOnce(
                [](std::string removed_id,
                   base::OnceCallback<void(RemoveResult)> done,
                   FetchResult verify_or_error) {
                  if (!verify_or_error.has_value()) {
                    std::move(done).Run(RemoveResult::kError);
                    return;
                  }
                  const bool still_present = std::any_of(
                      verify_or_error.value().begin(),
                      verify_or_error.value().end(),
                      [&](const auto& c) { return CredId(c) == removed_id; });
                  std::move(done).Run(still_present ? RemoveResult::kError
                                                    : RemoveResult::kRemoved);
                },
                target_id, std::move(cb)));
            return;
          }
        }
        std::move(cb).Run(RemoveResult::kNotFound);
      },
      weak_factory_.GetWeakPtr(), id, std::move(callback)));
}

void ElectronPasswordStore::ImportEntries(
    std::vector<PasswordImportEntry> entries,
    base::OnceCallback<void(PasswordImportResult)> callback) {
  FetchAllLogins(base::BindOnce(
      [](base::WeakPtr<ElectronPasswordStore> self,
         std::vector<PasswordImportEntry> items,
         base::OnceCallback<void(PasswordImportResult)> cb,
         FetchResult existing_or_error) {
        PasswordImportResult result;
        if (!self || !self->store_ || !existing_or_error.has_value()) {
          result.skipped = static_cast<int>(items.size());
          std::move(cb).Run(result);
          return;
        }

        std::set<std::pair<std::string, std::string>> existing_keys;
        for (const auto& cred : existing_or_error.value()) {
          if (!cred.blocked_by_user) {
            existing_keys.emplace(CredOrigin(cred),
                                  base::UTF16ToUTF8(cred.username_value));
          }
        }

        const base::Time now = base::Time::Now();
        std::vector<password_manager::StoredCredential> to_add;
        std::vector<std::pair<std::string, std::string>> attempted_keys;
        int pre_skipped = 0;
        for (const auto& entry : items) {
          const std::string norm_origin = NormalizeOrigin(entry.origin);
          if (norm_origin.empty() || entry.password.empty()) {
            pre_skipped++;
            continue;
          }
          auto key = std::make_pair(norm_origin, entry.username);
          if (existing_keys.contains(key)) {
            pre_skipped++;
            continue;
          }
          existing_keys.insert(key);
          attempted_keys.push_back(std::move(key));
          to_add.push_back(MakeCredential(norm_origin, entry.username,
                                          entry.password, entry.display_name,
                                          now, /*blocked_by_user=*/false));
        }

        if (to_add.empty()) {
          result.skipped = pre_skipped;
          std::move(cb).Run(result);
          return;
        }

        self->store_->AddLogins(
            std::move(to_add),
            base::BindOnce(
                [](base::WeakPtr<ElectronPasswordStore> inner_self,
                   std::vector<std::pair<std::string, std::string>> expected,
                   int already_skipped,
                   base::OnceCallback<void(PasswordImportResult)> done) {
                  if (!inner_self) {
                    PasswordImportResult res;
                    res.skipped =
                        already_skipped + static_cast<int>(expected.size());
                    std::move(done).Run(res);
                    return;
                  }
                  inner_self->FetchAllLogins(base::BindOnce(
                      [](std::vector<std::pair<std::string, std::string>> keys,
                         int skipped_before,
                         base::OnceCallback<void(PasswordImportResult)>
                             final_done,
                         FetchResult latest_or_error) {
                        PasswordImportResult final_res;
                        if (!latest_or_error.has_value()) {
                          final_res.skipped =
                              skipped_before + static_cast<int>(keys.size());
                          std::move(final_done).Run(final_res);
                          return;
                        }
                        std::set<std::pair<std::string, std::string>> persisted;
                        for (const auto& c : latest_or_error.value()) {
                          if (!c.blocked_by_user) {
                            persisted.emplace(
                                CredOrigin(c),
                                base::UTF16ToUTF8(c.username_value));
                          }
                        }
                        int failed_count = 0;
                        for (const auto& k : keys) {
                          if (persisted.contains(k)) {
                            final_res.imported++;
                          } else {
                            failed_count++;
                          }
                        }
                        final_res.skipped = skipped_before + failed_count;
                        std::move(final_done).Run(final_res);
                      },
                      std::move(expected), already_skipped, std::move(done)));
                },
                self, std::move(attempted_keys), pre_skipped, std::move(cb)));
      },
      weak_factory_.GetWeakPtr(), std::move(entries), std::move(callback)));
}

void ElectronPasswordStore::MarkUsed(const std::string& id) {
  if (id.empty())
    return;

  FetchAllLogins(base::BindOnce(
      [](base::WeakPtr<ElectronPasswordStore> self, std::string target_id,
         FetchResult result_or_error) {
        if (!self || !self->store_ || !result_or_error.has_value())
          return;
        for (const auto& cred : result_or_error.value()) {
          if (CredId(cred) == target_id && !cred.blocked_by_user) {
            password_manager::StoredCredential updated =
                password_manager::CloneStoredCredential(cred);
            updated.date_last_used = base::Time::Now();
            updated.times_used_in_html_form++;
            self->store_->UpdateLogin(std::move(updated));
            return;
          }
        }
      },
      weak_factory_.GetWeakPtr(), id));
}

void ElectronPasswordStore::EnsureStoreForClearIfPresent(
    base::OnceCallback<void(ClearStoreStatus)> callback) {
  if (store_) {
    std::move(callback).Run(ClearStoreStatus::kReady);
    return;
  }
  if (context_path_.empty()) {
    std::move(callback).Run(ClearStoreStatus::kNothingToClear);
    return;
  }

  base::FilePath db_path = context_path_.AppendASCII(kLoginDataFileName);
  base::ThreadPool::PostTaskAndReplyWithResult(
      FROM_HERE, {base::MayBlock(), base::TaskPriority::USER_VISIBLE},
      base::BindOnce(
          [](base::FilePath path) {
            if (!base::PathExists(path))
              return 0;  // Nothing persisted on disk.
            if (base::DirectoryExists(path))
              return -1;  // Corrupted/invalid path; do not treat as empty.
            return 1;
          },
          std::move(db_path)),
      base::BindOnce(
          [](base::WeakPtr<ElectronPasswordStore> self,
             base::OnceCallback<void(ClearStoreStatus)> cb, int probe_state) {
            if (!self) {
              std::move(cb).Run(ClearStoreStatus::kError);
              return;
            }
            if (self->store_) {
              std::move(cb).Run(ClearStoreStatus::kReady);
              return;
            }
            if (self->init_started_) {
              std::move(cb).Run(ClearStoreStatus::kError);
              return;
            }
            if (probe_state == 0) {
              std::move(cb).Run(ClearStoreStatus::kNothingToClear);
              return;
            }
            if (probe_state < 0) {
              std::move(cb).Run(ClearStoreStatus::kError);
              return;
            }
            self->EnsureInitialized();
            std::move(cb).Run(self->store_ ? ClearStoreStatus::kReady
                                           : ClearStoreStatus::kError);
          },
          weak_factory_.GetWeakPtr(), std::move(callback)));
}

void ElectronPasswordStore::ClearAll(
    base::OnceCallback<void(bool ok)> callback) {
  EnsureStoreForClearIfPresent(base::BindOnce(
      [](base::WeakPtr<ElectronPasswordStore> self,
         base::OnceCallback<void(bool ok)> cb, ClearStoreStatus status) {
        if (status == ClearStoreStatus::kNothingToClear) {
          if (self)
            self->blocked_origins_.clear();
          std::move(cb).Run(true);
          return;
        }
        if (status != ClearStoreStatus::kReady || !self || !self->store_) {
          std::move(cb).Run(false);
          return;
        }
        self->store_->RemoveLoginsCreatedBetween(
            FROM_HERE, base::Time(), base::Time::Max(),
            base::BindOnce(
                [](base::WeakPtr<ElectronPasswordStore> inner_self,
                   base::OnceCallback<void(bool ok)> done, bool ok) {
                  if (ok && inner_self)
                    inner_self->blocked_origins_.clear();
                  if (done)
                    std::move(done).Run(ok);
                },
                self, std::move(cb)));
      },
      weak_factory_.GetWeakPtr(), std::move(callback)));
}

void ElectronPasswordStore::ClearByOriginFilter(
    std::set<std::string> origins,
    bool invert_match,
    base::OnceCallback<void(bool ok)> callback) {
  EnsureStoreForClearIfPresent(base::BindOnce(
      [](base::WeakPtr<ElectronPasswordStore> self,
         std::set<std::string> filter_origins, bool invert,
         base::OnceCallback<void(bool ok)> cb, ClearStoreStatus status) {
        if (status == ClearStoreStatus::kNothingToClear) {
          std::move(cb).Run(true);
          return;
        }
        if (status != ClearStoreStatus::kReady || !self || !self->store_) {
          std::move(cb).Run(false);
          return;
        }
        self->FetchAllLogins(base::BindOnce(
            [](base::WeakPtr<ElectronPasswordStore> inner_self,
               std::set<std::string> targets, bool invert_filter,
               base::OnceCallback<void(bool ok)> done,
               FetchResult result_or_error) {
              if (!inner_self || !inner_self->store_ ||
                  !result_or_error.has_value()) {
                std::move(done).Run(false);
                return;
              }
              bool removed_any = false;
              for (const auto& cred : result_or_error.value()) {
                const bool in_set = targets.contains(CredOrigin(cred));
                if (in_set != invert_filter) {
                  inner_self->store_->RemoveLogin(
                      FROM_HERE, password_manager::CloneStoredCredential(cred));
                  removed_any = true;
                }
              }
              if (!removed_any) {
                std::move(done).Run(true);
                return;
              }
              inner_self->FetchAllLogins(base::BindOnce(
                  [](std::set<std::string> expected_targets,
                     bool expected_invert,
                     base::OnceCallback<void(bool ok)> final_done,
                     FetchResult final_result) {
                    if (!final_result.has_value()) {
                      std::move(final_done).Run(false);
                      return;
                    }
                    for (const auto& cred : final_result.value()) {
                      const bool in_set =
                          expected_targets.contains(CredOrigin(cred));
                      if (in_set != expected_invert) {
                        std::move(final_done).Run(false);
                        return;
                      }
                    }
                    std::move(final_done).Run(true);
                  },
                  std::move(targets), invert_filter, std::move(done)));
            },
            self, std::move(filter_origins), invert, std::move(cb)));
      },
      weak_factory_.GetWeakPtr(), std::move(origins), invert_match,
      std::move(callback)));
}

void ElectronPasswordStore::ClearOrigins(
    const std::vector<url::Origin>& origins,
    base::OnceCallback<void(bool ok)> callback) {
  if (origins.empty()) {
    std::move(callback).Run(true);
    return;
  }

  std::set<std::string> target_origins;
  for (const auto& origin : origins) {
    std::string norm = NormalizeOrigin(origin.Serialize());
    if (!norm.empty()) {
      target_origins.insert(norm);
    }
  }
  if (target_origins.empty()) {
    std::move(callback).Run(true);
    return;
  }

  ClearByOriginFilter(std::move(target_origins), /*invert_match=*/false,
                      std::move(callback));
}

void ElectronPasswordStore::ClearExceptOrigins(
    const std::vector<url::Origin>& excluded_origins,
    base::OnceCallback<void(bool ok)> callback) {
  std::set<std::string> preserved_origins;
  for (const auto& origin : excluded_origins) {
    std::string norm = NormalizeOrigin(origin.Serialize());
    if (!norm.empty())
      preserved_origins.insert(norm);
  }
  if (preserved_origins.empty()) {
    ClearAll(std::move(callback));
    return;
  }
  ClearByOriginFilter(std::move(preserved_origins), /*invert_match=*/true,
                      std::move(callback));
}

#else

void ElectronPasswordStore::ListSummaries(
    std::optional<std::string> origin_filter,
    base::OnceCallback<void(base::expected<std::vector<CredentialSummary>,
                                           std::string>)> callback) {
  std::move(callback).Run(std::vector<CredentialSummary>{});
}

void ElectronPasswordStore::GetSecret(
    const std::string& id,
    base::OnceCallback<void(std::optional<CredentialSecret>)> callback) {
  std::move(callback).Run(std::nullopt);
}

void ElectronPasswordStore::Save(
    const std::string& origin,
    const std::string& username,
    const std::string& password,
    const std::string& display_name,
    base::OnceCallback<void(std::optional<CredentialSummary>, std::string)>
        callback) {
  std::move(callback).Run(std::nullopt, "Password store unavailable");
}

void ElectronPasswordStore::MarkNeverForOrigin(
    const std::string& origin,
    base::OnceCallback<void(bool)> callback) {
  std::move(callback).Run(false);
}

void ElectronPasswordStore::Remove(
    const std::string& id,
    base::OnceCallback<void(RemoveResult)> callback) {
  std::move(callback).Run(id.empty() ? RemoveResult::kNotFound
                                     : RemoveResult::kError);
}

void ElectronPasswordStore::ImportEntries(
    std::vector<PasswordImportEntry> entries,
    base::OnceCallback<void(PasswordImportResult)> callback) {
  PasswordImportResult result;
  result.skipped = static_cast<int>(entries.size());
  std::move(callback).Run(result);
}

void ElectronPasswordStore::MarkUsed(const std::string& id) {}

void ElectronPasswordStore::ClearAll(
    base::OnceCallback<void(bool ok)> callback) {
  std::move(callback).Run(true);
}

void ElectronPasswordStore::ClearOrigins(
    const std::vector<url::Origin>& origins,
    base::OnceCallback<void(bool ok)> callback) {
  std::move(callback).Run(true);
}

void ElectronPasswordStore::ClearExceptOrigins(
    const std::vector<url::Origin>& excluded_origins,
    base::OnceCallback<void(bool ok)> callback) {
  std::move(callback).Run(true);
}

#endif  // BUILDFLAG(ENABLE_CHERRY_BROWSER_APIS)

// static
ElectronPasswordStore* ElectronPasswordStoreFactory::GetForBrowserContext(
    content::BrowserContext* context,
    bool create) {
  if (!context || context->IsOffTheRecord())
    return nullptr;
  return static_cast<ElectronPasswordStore*>(
      GetInstance()->GetServiceForBrowserContext(context, create));
}

// static
ElectronPasswordStoreFactory* ElectronPasswordStoreFactory::GetInstance() {
  static base::NoDestructor<ElectronPasswordStoreFactory> instance;
  return instance.get();
}

ElectronPasswordStoreFactory::ElectronPasswordStoreFactory()
    : BrowserContextKeyedServiceFactory(
          "ElectronPasswordStore",
          BrowserContextDependencyManager::GetInstance()) {}

ElectronPasswordStoreFactory::~ElectronPasswordStoreFactory() = default;

std::unique_ptr<KeyedService>
ElectronPasswordStoreFactory::BuildServiceInstanceForBrowserContext(
    content::BrowserContext* context) const {
  return std::make_unique<ElectronPasswordStore>(context);
}

content::BrowserContext* ElectronPasswordStoreFactory::GetBrowserContextToUse(
    content::BrowserContext* context) const {
  if (!context || context->IsOffTheRecord())
    return nullptr;
  return context;
}

}  // namespace electron::passwords
