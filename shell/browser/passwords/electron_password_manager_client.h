// Copyright (c) 2026 Cherry Studio.
// Use of this source code is governed by the MIT license that can be
// found in the LICENSE file.

#ifndef ELECTRON_SHELL_BROWSER_PASSWORDS_ELECTRON_PASSWORD_MANAGER_CLIENT_H_
#define ELECTRON_SHELL_BROWSER_PASSWORDS_ELECTRON_PASSWORD_MANAGER_CLIENT_H_

#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "base/functional/callback.h"
#include "base/memory/raw_ptr.h"
#include "base/memory/weak_ptr.h"
#include "content/public/browser/frame_tree_node_id.h"
#include "content/public/browser/weak_document_ptr.h"
#include "content/public/browser/web_contents_observer.h"
#include "content/public/browser/web_contents_user_data.h"
#include "electron/buildflags/buildflags.h"

#if BUILDFLAG(ENABLE_CHERRY_BROWSER_APIS)
#include "components/autofill/core/common/form_data.h"
#include "components/autofill/core/common/unique_ids.h"
#include "components/metrics/profile_metrics_service.h"
#include "components/password_manager/core/browser/credentials_filter.h"
#include "components/password_manager/core/browser/password_feature_manager_impl.h"
#include "components/password_manager/core/browser/password_manager.h"
#include "components/password_manager/core/browser/password_manager_client.h"
#include "components/password_manager/core/browser/undo_password_change_controller.h"
#include "gin/per_isolate_data.h"
#include "ui/gfx/geometry/rect_f.h"
#include "v8/include/v8-forward.h"
#endif  // BUILDFLAG(ENABLE_CHERRY_BROWSER_APIS)

namespace content {
class RenderFrameHost;
class WebContents;
}  // namespace content

namespace electron::passwords {

#if BUILDFLAG(ENABLE_CHERRY_BROWSER_APIS)

class ElectronCredentialsFilter final
    : public password_manager::CredentialsFilter {
 public:
  ElectronCredentialsFilter() = default;
  ~ElectronCredentialsFilter() override = default;

  bool ShouldSave(const password_manager::PasswordForm& form) const override;
  bool ShouldSaveGaiaPasswordHash(
      const password_manager::PasswordForm& form) const override;
  bool ShouldSaveEnterprisePasswordHash(
      const password_manager::PasswordForm& form) const override;
  bool IsSyncAccountEmail(const std::string& username) const override;
};

// Headless Chromium PasswordManagerClient for Electron WebContents. Integrates
// with Chromium's PasswordManager + ContentPasswordManagerDriverFactory while
// bridging zero-plaintext save prompts and autofill suggestions to JS events.
class ElectronPasswordManagerClient final
    : public password_manager::PasswordManagerClient,
      public content::WebContentsObserver,
      public content::WebContentsUserData<ElectronPasswordManagerClient>,
      private gin::PerIsolateData::DisposeObserver {
 public:
  ~ElectronPasswordManagerClient() override;

  ElectronPasswordManagerClient(const ElectronPasswordManagerClient&) = delete;
  ElectronPasswordManagerClient& operator=(
      const ElectronPasswordManagerClient&) = delete;

  // Verifies frame liveliness, active lifecycle, enabled non-OTR store,
  // non-DANGEROUS security state (all schemes), trustworthy origin, and
  // same-site trustworthy ancestor chain.
  bool IsFrameEligibleForPasswordAutofill(
      content::RenderFrameHost* rfh,
      std::string* out_origin,
      std::string* out_reason = nullptr) const;

  void ShowPasswordSuggestionsForField(content::RenderFrameHost* rfh,
                                       const autofill::FormData& form,
                                       autofill::FieldRendererId field_id,
                                       const gfx::RectF& bounds_in_root_coords,
                                       const std::string& field_kind,
                                       const std::string& typed_value);

  void FillSavedCredentialForFrame(
      content::RenderFrameHost* target_rfh,
      const std::string& credential_id,
      bool submit,
      base::OnceCallback<void(bool, std::string)> callback);

  // password_manager::PasswordManagerClient:
  using PasswordManagerClient::IsFillingEnabled;
  using PasswordManagerClient::IsSavingAndFillingEnabled;
  bool IsSavingAndFillingEnabled(
      const url::Origin& origin,
      base::optional_ref<const GURL> url) const override;
  bool IsFillingEnabled(const url::Origin& origin,
                        base::optional_ref<const GURL> url) const override;
  bool IsAutoSignInEnabled() const override;
  bool IsOffTheRecord() const override;
  bool IsCommittedMainFrameSecure() const override;
  bool PromptUserToSaveOrUpdatePassword(
      std::unique_ptr<password_manager::PasswordFormManagerForUI> form_to_save,
      bool is_update) override;
  void PromptUserToMovePasswordToAccount(
      std::unique_ptr<password_manager::PasswordFormManagerForUI> form_to_move)
      override;
  void ShowManualFallbackForSaving(
      std::unique_ptr<password_manager::PasswordFormManagerForUI> form_to_save,
      bool has_generated_password,
      bool is_update) override;
  void HideManualFallbackForSaving() override;
  void FocusedInputChanged(
      password_manager::PasswordManagerDriver* driver,
      autofill::FieldRendererId focused_field_id,
      autofill::mojom::FocusedFieldType focused_field_type) override;
  bool PromptUserToChooseCredentials(
      std::vector<std::unique_ptr<password_manager::PasswordForm>> local_forms,
      const url::Origin& origin,
      CredentialsCallback callback) override;
  void NotifyUserAutoSignin(
      std::vector<std::unique_ptr<password_manager::PasswordForm>> local_forms,
      const url::Origin& origin) override;
  void NotifyUserCouldBeAutoSignedIn(
      std::unique_ptr<password_manager::PasswordForm> form) override;
  void NotifySuccessfulLoginWithExistingPassword(
      std::unique_ptr<password_manager::PasswordFormManagerForUI>
          submitted_manager) override;
  void NotifyKeychainError() override;
  bool IsPasswordChangeOngoing() override;
  void NotifyStorePasswordCalled() override;
  void AutomaticPasswordSave(
      std::unique_ptr<password_manager::PasswordFormManagerForUI>
          saved_form_manager,
      bool is_update_confirmation) override;
  PrefService* GetPrefs() const override;
  metrics::ProfileMetricsService* GetProfileMetricsService() override;
  PrefService* GetLocalStatePrefs() const override;
  const syncer::SyncService* GetSyncService() const override;
  affiliations::AffiliationService* GetAffiliationService() override;
  password_manager::PasswordStoreInterface* GetProfilePasswordStore()
      const override;
  password_manager::PasswordStoreInterface* GetAccountPasswordStore()
      const override;
  password_manager::PasswordReuseManager* GetPasswordReuseManager()
      const override;
  password_manager::PasswordChangeServiceInterface* GetPasswordChangeService()
      const override;
  const password_manager::PasswordManagerInterface* GetPasswordManager()
      const override;
  const password_manager::PasswordFeatureManager* GetPasswordFeatureManager()
      const override;
  password_manager::UndoPasswordChangeController*
  GetUndoPasswordChangeController() override;
  const GURL& GetLastCommittedURL() const override;
  url::Origin GetLastCommittedOrigin() const override;
  const password_manager::CredentialsFilter* GetStoreResultFilter()
      const override;
#if BUILDFLAG(SAFE_BROWSING_AVAILABLE) || BUILDFLAG(IS_IOS)
  safe_browsing::PasswordProtectionService* GetPasswordProtectionService()
      const override;
#endif
#if defined(ON_FOCUS_PING_ENABLED) && BUILDFLAG(SAFE_BROWSING_AVAILABLE)
  void CheckSafeBrowsingReputation(const GURL& form_action,
                                   const GURL& frame_url) override;
#endif
  ukm::SourceId GetUkmSourceId() override;
  password_manager::PasswordManagerMetricsRecorder* GetMetricsRecorder()
      override;
#if BUILDFLAG(IS_ANDROID)
  password_manager::FirstCctPageLoadPasswordsUkmRecorder*
  GetFirstCctPageLoadUkmRecorder() override;
  void PotentialSaveFormSubmitted() override;
#endif
  signin::IdentityManager* GetIdentityManager() override;
  const signin::IdentityManager* GetIdentityManager() const override;
  scoped_refptr<network::SharedURLLoaderFactory> GetURLLoaderFactory() override;
  bool IsIsolationForPasswordSitesEnabled() const override;
  bool IsNewTabPage() const override;
#if BUILDFLAG(IS_WIN) || BUILDFLAG(IS_LINUX) || BUILDFLAG(IS_MAC) || \
    BUILDFLAG(IS_CHROMEOS)
  void OpenPasswordDetailsBubble(
      const password_manager::PasswordForm& form) override;
  void MaybeShowSavePasswordPrimingPromo(const url::Origin& origin) override;
#endif
#if !BUILDFLAG(IS_IOS)
  std::unique_ptr<
      password_manager::PasswordCrossDomainConfirmationPopupController>
  ShowCrossDomainConfirmationPopup(
      const gfx::RectF& element_bounds,
      base::i18n::TextDirection text_direction,
      const GURL& domain,
      const std::u16string& password_hostname,
      bool show_warning_text,
      base::OnceClosure confirmation_callback) override;
#endif

 private:
  friend class content::WebContentsUserData<ElectronPasswordManagerClient>;
  explicit ElectronPasswordManagerClient(content::WebContents* web_contents);

  // content::WebContentsObserver:
  void WebContentsDestroyed() override;

  class SavePromptState;
  void InvalidateSavePrompts();
  void RemoveSavePrompt(SavePromptState* state);

  // gin::PerIsolateData::DisposeObserver:
  void OnBeforeDispose(v8::Isolate* isolate) override;
  void OnBeforeMicrotasksRunnerDispose(v8::Isolate* isolate) override;
  void OnDisposed() override;

  bool IsPageSafeAndTrustworthy(const url::Origin& origin,
                                std::string* out_origin,
                                std::string* out_reason = nullptr) const;
  bool ResolveLoginFieldsForFrame(
      content::RenderFrameHost* rfh,
      autofill::FormRendererId target_form_id,
      autofill::FieldRendererId target_field_id,
      autofill::FieldRendererId fallback_username_id,
      autofill::FieldRendererId fallback_password_id,
      autofill::FieldRendererId* out_username_id,
      autofill::FieldRendererId* out_password_id);
  void FillCredentialIntoVerifiedFrame(
      content::WeakDocumentPtr weak_doc,
      content::FrameTreeNodeId ftn_id,
      std::string expected_origin,
      autofill::FormRendererId target_form_id,
      autofill::FieldRendererId target_field_id,
      autofill::FieldRendererId fallback_username_id,
      autofill::FieldRendererId fallback_password_id,
      std::string credential_id,
      std::string username,
      std::string password,
      bool submit,
      base::OnceCallback<void(bool, std::string)> callback);

  password_manager::PasswordManager password_manager_{this};
  password_manager::PasswordFeatureManagerImpl password_feature_manager_;
  ElectronCredentialsFilter credentials_filter_;
  metrics::ProfileMetricsService profile_metrics_service_;
  password_manager::UndoPasswordChangeController
      undo_password_change_controller_;
  raw_ptr<v8::Isolate> observed_isolate_ = nullptr;
  bool isolate_disposed_ = false;
  std::vector<scoped_refptr<SavePromptState>> active_save_prompts_;

  base::WeakPtrFactory<ElectronPasswordManagerClient> weak_factory_{this};

  WEB_CONTENTS_USER_DATA_KEY_DECL();
};

#endif  // BUILDFLAG(ENABLE_CHERRY_BROWSER_APIS)

}  // namespace electron::passwords

#endif  // ELECTRON_SHELL_BROWSER_PASSWORDS_ELECTRON_PASSWORD_MANAGER_CLIENT_H_
