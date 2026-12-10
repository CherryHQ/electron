// Copyright (c) 2026 Cherry Studio.
// Use of this source code is governed by the MIT license that can be
// found in the LICENSE file.

#include "shell/browser/passwords/electron_password_manager_client.h"

#if BUILDFLAG(ENABLE_CHERRY_BROWSER_APIS)

#include <algorithm>
#include <cmath>
#include <map>
#include <string>
#include <utility>
#include <vector>

#include "base/containers/flat_set.h"
#include "base/functional/bind.h"
#include "base/functional/callback_helpers.h"
#include "base/memory/ref_counted.h"
#include "base/strings/string_util.h"
#include "base/strings/utf_string_conversions.h"
#include "base/uuid.h"
#include "chrome/browser/browser_process.h"
#include "components/autofill/core/common/form_field_data.h"
#include "components/password_manager/content/browser/content_password_manager_driver.h"
#include "components/password_manager/content/browser/content_password_manager_driver_factory.h"
#include "components/password_manager/core/browser/password_cross_domain_confirmation_popup_controller.h"
#include "components/password_manager/core/browser/password_form.h"
#include "components/password_manager/core/browser/password_form_cache.h"
#include "components/password_manager/core/browser/password_form_manager.h"
#include "components/password_manager/core/browser/password_form_manager_for_ui.h"
#include "components/security_state/core/security_state.h"
#include "content/public/browser/browser_context.h"
#include "content/public/browser/render_frame_host.h"
#include "content/public/browser/render_process_host.h"
#include "content/public/browser/storage_partition.h"
#include "content/public/browser/web_contents.h"
#include "mojo/public/cpp/bindings/associated_remote.h"
#include "mojo/public/cpp/bindings/callback_helpers.h"
#include "net/base/schemeful_site.h"
#include "services/network/public/cpp/shared_url_loader_factory.h"
#include "shell/browser/api/electron_api_web_contents.h"
#include "shell/browser/electron_autofill_driver.h"
#include "shell/browser/electron_autofill_driver_factory.h"
#include "shell/browser/electron_browser_context.h"
#include "shell/browser/javascript_environment.h"
#include "shell/browser/passwords/electron_password_store.h"
#include "shell/browser/security/security_state_helper.h"
#include "shell/common/api/api.mojom.h"
#include "shell/common/gin_helper/dictionary.h"
#include "third_party/blink/public/common/associated_interfaces/associated_interface_provider.h"
#include "url/gurl.h"
#include "v8/include/v8-function.h"

namespace electron::passwords {

namespace {

class SuggestionSessionState : public base::RefCounted<SuggestionSessionState> {
 public:
  bool resolved = false;
  content::WeakDocumentPtr weak_doc;
  content::FrameTreeNodeId ftn_id;
  std::string origin;
  autofill::FormRendererId form_id;
  autofill::FieldRendererId trigger_field_id;
  autofill::FieldRendererId fallback_username_id;
  autofill::FieldRendererId fallback_password_id;
  std::map<std::string, std::string> item_to_credential_id;

 private:
  friend class base::RefCounted<SuggestionSessionState>;
  ~SuggestionSessionState() = default;
};

bool IsNewOrConfirmationPasswordTarget(
    const password_manager::PasswordForm& parsed,
    autofill::FieldRendererId target_field_id) {
  if (target_field_id.is_null())
    return false;
  if (parsed.new_password_element_renderer_id == target_field_id ||
      parsed.confirmation_password_element_renderer_id == target_field_id) {
    return true;
  }
  for (const auto& field : parsed.form_data.fields()) {
    if (field.renderer_id() == target_field_id &&
        AutofillDriver::IsNewPasswordField(field)) {
      return true;
    }
  }
  return false;
}

bool PasswordFormHasTarget(const password_manager::PasswordForm& parsed,
                           autofill::FormRendererId target_form_id,
                           autofill::FieldRendererId target_field_id) {
  if (!target_form_id.is_null() &&
      parsed.form_data.renderer_id() == target_form_id) {
    return true;
  }
  if (!target_field_id.is_null()) {
    if (parsed.username_element_renderer_id == target_field_id ||
        parsed.password_element_renderer_id == target_field_id ||
        parsed.new_password_element_renderer_id == target_field_id ||
        parsed.confirmation_password_element_renderer_id == target_field_id) {
      return true;
    }
    for (const auto& field : parsed.form_data.fields()) {
      if (field.renderer_id() == target_field_id)
        return true;
    }
  }
  return false;
}

}  // namespace

class ElectronPasswordManagerClient::SavePromptState
    : public base::RefCounted<SavePromptState> {
 public:
  bool resolved = false;
  std::unique_ptr<password_manager::PasswordFormManagerForUI> form_manager;
  bool is_update = false;

  void Invalidate() {
    resolved = true;
    form_manager.reset();
  }

 private:
  friend class base::RefCounted<SavePromptState>;
  ~SavePromptState() = default;
};

bool ElectronCredentialsFilter::ShouldSave(
    const password_manager::PasswordForm& form) const {
  return true;
}

bool ElectronCredentialsFilter::ShouldSaveGaiaPasswordHash(
    const password_manager::PasswordForm& form) const {
  return false;
}

bool ElectronCredentialsFilter::ShouldSaveEnterprisePasswordHash(
    const password_manager::PasswordForm& form) const {
  return false;
}

bool ElectronCredentialsFilter::IsSyncAccountEmail(
    const std::string& username) const {
  return false;
}

WEB_CONTENTS_USER_DATA_KEY_IMPL(ElectronPasswordManagerClient);

ElectronPasswordManagerClient::ElectronPasswordManagerClient(
    content::WebContents* web_contents)
    : content::WebContentsObserver(web_contents),
      content::WebContentsUserData<ElectronPasswordManagerClient>(
          *web_contents),
      password_feature_manager_(
          static_cast<ElectronBrowserContext*>(
              web_contents->GetBrowserContext())
              ->prefs(),
          g_browser_process ? g_browser_process->local_state() : nullptr,
          /*sync_service=*/nullptr) {
  password_manager::ContentPasswordManagerDriverFactory::CreateForWebContents(
      web_contents, this);
  if (v8::Isolate* isolate = JavascriptEnvironment::GetIsolate()) {
    observed_isolate_ = isolate;
    if (auto* data = gin::PerIsolateData::From(isolate))
      data->AddDisposeObserver(this);
  }
}

ElectronPasswordManagerClient::~ElectronPasswordManagerClient() {
  InvalidateSavePrompts();
  if (observed_isolate_) {
    if (auto* data = gin::PerIsolateData::From(observed_isolate_))
      data->RemoveDisposeObserver(this);
    observed_isolate_ = nullptr;
  }
}

void ElectronPasswordManagerClient::InvalidateSavePrompts() {
  for (const auto& prompt : active_save_prompts_) {
    prompt->Invalidate();
  }
  active_save_prompts_.clear();
}

void ElectronPasswordManagerClient::RemoveSavePrompt(SavePromptState* state) {
  std::erase_if(active_save_prompts_,
                [state](const scoped_refptr<SavePromptState>& entry) {
                  return entry.get() == state;
                });
}

void ElectronPasswordManagerClient::WebContentsDestroyed() {
  weak_factory_.InvalidateWeakPtrs();
  InvalidateSavePrompts();
  // Tear down the driver factory before WebContentsUserData cleanup so its
  // raw_ptr<PasswordManagerClient> never dangles past this object's lifetime.
  web_contents()->RemoveUserData(
      password_manager::ContentPasswordManagerDriverFactory::UserDataKey());
}

void ElectronPasswordManagerClient::OnBeforeDispose(v8::Isolate* isolate) {
  isolate_disposed_ = true;
  if (observed_isolate_ == isolate) {
    if (auto* data = gin::PerIsolateData::From(isolate))
      data->RemoveDisposeObserver(this);
    observed_isolate_ = nullptr;
  }
}

void ElectronPasswordManagerClient::OnBeforeMicrotasksRunnerDispose(
    v8::Isolate* isolate) {
  OnBeforeDispose(isolate);
}

void ElectronPasswordManagerClient::OnDisposed() {
  isolate_disposed_ = true;
  observed_isolate_ = nullptr;
}

bool ElectronPasswordManagerClient::IsPageSafeAndTrustworthy(
    const url::Origin& origin,
    std::string* out_origin,
    std::string* out_reason) const {
  if (origin.opaque()) {
    if (out_reason)
      *out_reason = "insecure_context";
    return false;
  }
  const std::string normalized =
      ElectronPasswordStore::NormalizeOrigin(origin.Serialize());
  if (!ElectronPasswordStore::IsSecureAutofillOrigin(normalized)) {
    if (out_reason)
      *out_reason = "insecure_context";
    return false;
  }
  // Treat DANGEROUS security state (including phishing/malware overrides on
  // http://localhost or http://127.0.0.1) as unsafe across all schemes.
  if (browser_apis::BuildSecurityState(web_contents()).level ==
      security_state::DANGEROUS) {
    if (out_reason)
      *out_reason = "insecure_context";
    return false;
  }
  if (out_origin)
    *out_origin = normalized;
  return true;
}

bool ElectronPasswordManagerClient::IsFrameEligibleForPasswordAutofill(
    content::RenderFrameHost* rfh,
    std::string* out_origin,
    std::string* out_reason) const {
  if (!rfh || !rfh->IsRenderFrameLive() || !rfh->IsActive() ||
      rfh->IsCredentialless() || rfh->GetProcess()->IsPdf() ||
      rfh->IsInLifecycleState(
          content::RenderFrameHost::LifecycleState::kPrerendering) ||
      web_contents()->IsBeingDestroyed()) {
    if (out_reason)
      *out_reason = "no_login_form";
    return false;
  }
  auto* store = ElectronPasswordStore::FromBrowserContextIfExists(
      web_contents()->GetBrowserContext());
  if (IsOffTheRecord() || !store || !store->IsEnabled()) {
    if (out_reason)
      *out_reason = "not_found";
    return false;
  }

  std::string frame_origin;
  if (!IsPageSafeAndTrustworthy(rfh->GetLastCommittedOrigin(), &frame_origin,
                                out_reason)) {
    return false;
  }

  const net::SchemefulSite frame_site(rfh->GetLastCommittedOrigin());
  for (content::RenderFrameHost* parent = rfh->GetParent(); parent;
       parent = parent->GetParent()) {
    const url::Origin& parent_origin = parent->GetLastCommittedOrigin();
    const std::string norm_parent =
        ElectronPasswordStore::NormalizeOrigin(parent_origin.Serialize());
    if (parent_origin.opaque() ||
        !ElectronPasswordStore::IsSecureAutofillOrigin(norm_parent) ||
        net::SchemefulSite(parent_origin) != frame_site) {
      if (out_reason)
        *out_reason = "origin_mismatch";
      return false;
    }
  }

  if (out_origin)
    *out_origin = std::move(frame_origin);
  return true;
}

bool ElectronPasswordManagerClient::IsSavingAndFillingEnabled(
    const url::Origin& origin,
    base::optional_ref<const GURL> url) const {
  return IsFillingEnabled(origin, url);
}

bool ElectronPasswordManagerClient::IsFillingEnabled(
    const url::Origin& origin,
    base::optional_ref<const GURL> url) const {
  if (IsOffTheRecord() || web_contents()->IsBeingDestroyed())
    return false;
  auto* store = ElectronPasswordStore::FromBrowserContextIfExists(
      web_contents()->GetBrowserContext());
  if (!store || !store->IsEnabled())
    return false;
  return IsPageSafeAndTrustworthy(origin, /*out_origin=*/nullptr);
}

bool ElectronPasswordManagerClient::IsAutoSignInEnabled() const {
  return false;
}

bool ElectronPasswordManagerClient::IsOffTheRecord() const {
  return web_contents()->GetBrowserContext()->IsOffTheRecord();
}

bool ElectronPasswordManagerClient::IsCommittedMainFrameSecure() const {
  content::RenderFrameHost* main_rfh = web_contents()->GetPrimaryMainFrame();
  if (!main_rfh)
    return false;
  return IsPageSafeAndTrustworthy(main_rfh->GetLastCommittedOrigin(),
                                  /*out_origin=*/nullptr);
}

bool ElectronPasswordManagerClient::PromptUserToSaveOrUpdatePassword(
    std::unique_ptr<password_manager::PasswordFormManagerForUI> form_to_save,
    bool is_update) {
  if (!form_to_save || isolate_disposed_ || !observed_isolate_ ||
      web_contents()->IsBeingDestroyed() || form_to_save->IsBlocklisted()) {
    return false;
  }
  const password_manager::PasswordForm& pending =
      form_to_save->GetPendingCredentials();
  if (pending.password_value.empty())
    return false;

  const std::string origin =
      ElectronPasswordStore::NormalizeOrigin(form_to_save->GetURL().spec());
  if (origin.empty())
    return false;

  std::string main_origin;
  if (!IsFrameEligibleForPasswordAutofill(web_contents()->GetPrimaryMainFrame(),
                                          &main_origin)) {
    return false;
  }
  if (auto* store = ElectronPasswordStore::FromBrowserContextIfExists(
          web_contents()->GetBrowserContext())) {
    if (store->IsOriginBlocked(origin))
      return false;
  }

  api::WebContents* api_wc = api::WebContents::From(web_contents());
  if (!api_wc)
    return false;

  v8::Isolate* isolate = observed_isolate_;
  v8::HandleScope handle_scope(isolate);
  v8::Local<v8::Object> wrapper;
  if (!api_wc->GetWrapper(isolate).ToLocal(&wrapper))
    return false;
  v8::Context::Scope context_scope(wrapper->GetCreationContextChecked());

  auto state = base::MakeRefCounted<SavePromptState>();
  state->is_update = is_update;
  state->form_manager = std::move(form_to_save);
  active_save_prompts_.push_back(state);

  const std::string username_utf8 = base::UTF16ToUTF8(pending.username_value);
  const std::string prompt_id =
      base::Uuid::GenerateRandomV4().AsLowercaseString();

  auto prompt_dict = gin_helper::Dictionary::CreateEmpty(isolate);
  prompt_dict.Set("promptId", prompt_id);
  prompt_dict.Set("origin", origin);
  prompt_dict.Set("username", username_utf8);
  prompt_dict.Set("isUpdate", is_update);

  prompt_dict.SetMethod(
      "accept", base::BindRepeating(
                    [](base::WeakPtr<ElectronPasswordManagerClient> client,
                       scoped_refptr<SavePromptState> st) {
                      if (!client || st->resolved || !st->form_manager)
                        return;
                      st->resolved = true;
                      st->form_manager->Save();
                      st->form_manager.reset();
                      client->RemoveSavePrompt(st.get());
                    },
                    weak_factory_.GetWeakPtr(), state));

  prompt_dict.SetMethod(
      "reject", base::BindRepeating(
                    [](base::WeakPtr<ElectronPasswordManagerClient> client,
                       scoped_refptr<SavePromptState> st) {
                      if (!client || st->resolved || !st->form_manager)
                        return;
                      st->resolved = true;
                      st->form_manager->OnNoInteraction(st->is_update);
                      st->form_manager.reset();
                      client->RemoveSavePrompt(st.get());
                    },
                    weak_factory_.GetWeakPtr(), state));

  prompt_dict.SetMethod(
      "neverForSite",
      base::BindRepeating(
          [](base::WeakPtr<ElectronPasswordManagerClient> client,
             scoped_refptr<SavePromptState> st) {
            if (!client || st->resolved || !st->form_manager)
              return;
            st->resolved = true;
            st->form_manager->OnNeverClicked();
            st->form_manager.reset();
            client->RemoveSavePrompt(st.get());
          },
          weak_factory_.GetWeakPtr(), state));

  api_wc->Emit("password-save-prompt", prompt_dict.GetHandle());
  return true;
}

void ElectronPasswordManagerClient::ShowPasswordSuggestionsForField(
    content::RenderFrameHost* rfh,
    const autofill::FormData& form,
    autofill::FieldRendererId field_id,
    const gfx::RectF& bounds_in_root_coords,
    const std::string& field_kind,
    const std::string& typed_value) {
  std::string origin;
  if (!IsFrameEligibleForPasswordAutofill(rfh, &origin))
    return;

  auto* pm_driver =
      password_manager::ContentPasswordManagerDriver::GetForRenderFrameHost(
          rfh);
  if (pm_driver) {
    if (auto* form_cache = password_manager_.GetPasswordFormCache()) {
      for (const auto& manager : form_cache->GetFormManagers()) {
        if (manager->GetDriver().get() != pm_driver)
          continue;
        const password_manager::PasswordForm* parsed =
            manager->GetParsedObservedForm();
        if (!parsed ||
            !PasswordFormHasTarget(*parsed, form.renderer_id(), field_id)) {
          continue;
        }
        if (parsed->password_element_renderer_id.is_null() ||
            IsNewOrConfirmationPasswordTarget(*parsed, field_id)) {
          return;
        }
      }
    }
  }

  auto* store = ElectronPasswordStore::FromBrowserContextIfExists(
      web_contents()->GetBrowserContext());
  if (!store || !store->IsEnabled())
    return;

  content::WeakDocumentPtr weak_doc = rfh->GetWeakDocumentPtr();
  content::FrameTreeNodeId ftn_id = rfh->GetFrameTreeNodeId();
  int routing_id = rfh->GetRoutingID();
  int process_id = rfh->GetProcess()->GetID().GetUnsafeValue();
  std::string lower_query = base::ToLowerASCII(typed_value);
  autofill::FormRendererId form_id = form.renderer_id();
  autofill::FieldRendererId fallback_username_id;
  autofill::FieldRendererId fallback_password_id;
  AutofillDriver::ExtractLoginFieldsFromForm(
      form, field_id, &fallback_username_id, &fallback_password_id);

  store->ListSummaries(
      origin,
      base::BindOnce(
          [](base::WeakPtr<ElectronPasswordManagerClient> self,
             content::WeakDocumentPtr weak_doc, content::FrameTreeNodeId ftn_id,
             int routing_id, int process_id, std::string origin,
             autofill::FormRendererId form_id,
             autofill::FieldRendererId trigger_field_id,
             autofill::FieldRendererId fallback_username_id,
             autofill::FieldRendererId fallback_password_id,
             gfx::RectF popup_bounds, std::string kind, std::string lower_query,
             base::expected<std::vector<CredentialSummary>, std::string>
                 items_or_error) {
            if (!self || self->isolate_disposed_ || !self->observed_isolate_ ||
                !items_or_error.has_value()) {
              return;
            }
            const auto& items = items_or_error.value();
            content::RenderFrameHost* rfh = weak_doc.AsRenderFrameHostIfValid();
            if (!rfh || rfh->GetFrameTreeNodeId() != ftn_id)
              return;
            std::string current_origin;
            if (!self->IsFrameEligibleForPasswordAutofill(rfh,
                                                          &current_origin) ||
                current_origin != origin) {
              return;
            }
            api::WebContents* api_wc =
                api::WebContents::From(self->web_contents());
            if (!api_wc)
              return;

            std::vector<CredentialSummary> usable;
            for (const auto& item : items) {
              if (item.blocked_by_user)
                continue;
              if (kind == "username" && !lower_query.empty() &&
                  base::ToLowerASCII(item.username).find(lower_query) ==
                      std::string::npos) {
                continue;
              }
              usable.push_back(item);
            }
            if (usable.empty())
              return;

            v8::Isolate* isolate = self->observed_isolate_;
            v8::HandleScope handle_scope(isolate);
            v8::Local<v8::Object> wrapper;
            if (!api_wc->GetWrapper(isolate).ToLocal(&wrapper))
              return;
            v8::Context::Scope context_scope(
                wrapper->GetCreationContextChecked());

            auto state = base::MakeRefCounted<SuggestionSessionState>();
            state->weak_doc = weak_doc;
            state->ftn_id = ftn_id;
            state->origin = origin;
            state->form_id = form_id;
            state->trigger_field_id = trigger_field_id;
            state->fallback_username_id = fallback_username_id;
            state->fallback_password_id = fallback_password_id;

            const std::string request_id =
                base::Uuid::GenerateRandomV4().AsLowercaseString();
            const std::string host = GURL(origin).GetHost();

            v8::Local<v8::Array> js_items =
                v8::Array::New(isolate, static_cast<int>(usable.size()));
            v8::Local<v8::Context> ctx = isolate->GetCurrentContext();
            for (size_t i = 0; i < usable.size(); ++i) {
              const auto& entry = usable[i];
              std::string item_id =
                  base::Uuid::GenerateRandomV4().AsLowercaseString();
              state->item_to_credential_id.emplace(item_id, entry.id);

              auto item_dict = gin_helper::Dictionary::CreateEmpty(isolate);
              item_dict.Set("id", item_id);
              item_dict.Set("label",
                            entry.username.empty() ? host : entry.username);
              item_dict.Set("sublabel", host);
              item_dict.Set("credentialId", entry.id);
              js_items
                  ->Set(ctx, static_cast<uint32_t>(i), item_dict.GetHandle())
                  .Check();
            }

            auto bounds_dict = gin_helper::Dictionary::CreateEmpty(isolate);
            bounds_dict.Set("x",
                            static_cast<int>(std::lround(popup_bounds.x())));
            bounds_dict.Set("y",
                            static_cast<int>(std::lround(popup_bounds.y())));
            bounds_dict.Set(
                "width", static_cast<int>(std::lround(popup_bounds.width())));
            bounds_dict.Set(
                "height", static_cast<int>(std::lround(popup_bounds.height())));

            auto payload = gin_helper::Dictionary::CreateEmpty(isolate);
            payload.Set("requestId", request_id);
            payload.Set("frameId", routing_id);
            payload.Set("processId", process_id);
            payload.Set("origin", origin);
            payload.Set("bounds", bounds_dict.GetHandle());
            payload.Set("kind", kind);
            payload.Set("items", js_items);

            payload.SetMethod(
                "select",
                base::BindRepeating(
                    [](base::WeakPtr<ElectronPasswordManagerClient> client,
                       scoped_refptr<SuggestionSessionState> st,
                       const std::string& item_id) {
                      if (!client || st->resolved)
                        return;
                      auto it = st->item_to_credential_id.find(item_id);
                      if (it == st->item_to_credential_id.end())
                        return;
                      st->resolved = true;
                      const std::string cred_id = it->second;
                      content::RenderFrameHost* target =
                          st->weak_doc.AsRenderFrameHostIfValid();
                      if (!target ||
                          target->GetFrameTreeNodeId() != st->ftn_id) {
                        return;
                      }
                      auto* pw_store =
                          ElectronPasswordStore::FromBrowserContextIfExists(
                              client->web_contents()->GetBrowserContext());
                      if (!pw_store || !pw_store->IsEnabled())
                        return;
                      pw_store->GetSecret(
                          cred_id,
                          base::BindOnce(
                              [](base::WeakPtr<ElectronPasswordManagerClient> c,
                                 content::WeakDocumentPtr doc,
                                 content::FrameTreeNodeId node_id,
                                 std::string expected_orig,
                                 autofill::FormRendererId target_form_id,
                                 autofill::FieldRendererId target_field_id,
                                 autofill::FieldRendererId fb_username_id,
                                 autofill::FieldRendererId fb_password_id,
                                 std::string cid,
                                 std::optional<CredentialSecret> secret) {
                                if (!c || !secret)
                                  return;
                                c->FillCredentialIntoVerifiedFrame(
                                    doc, node_id, expected_orig, target_form_id,
                                    target_field_id, fb_username_id,
                                    fb_password_id, cid,
                                    secret->summary.username, secret->password,
                                    /*submit=*/false, base::DoNothing());
                              },
                              client, st->weak_doc, st->ftn_id, st->origin,
                              st->form_id, st->trigger_field_id,
                              st->fallback_username_id,
                              st->fallback_password_id, cred_id));
                    },
                    self, state));

            payload.SetMethod("dismiss",
                              base::BindRepeating(
                                  [](scoped_refptr<SuggestionSessionState> st) {
                                    st->resolved = true;
                                  },
                                  state));

            api_wc->Emit("autofill-suggestions", payload.GetHandle());
          },
          weak_factory_.GetWeakPtr(), weak_doc, ftn_id, routing_id, process_id,
          origin, form_id, field_id, fallback_username_id, fallback_password_id,
          bounds_in_root_coords, field_kind, std::move(lower_query)));
}

bool ElectronPasswordManagerClient::ResolveLoginFieldsForFrame(
    content::RenderFrameHost* rfh,
    autofill::FormRendererId target_form_id,
    autofill::FieldRendererId target_field_id,
    autofill::FieldRendererId fallback_username_id,
    autofill::FieldRendererId fallback_password_id,
    autofill::FieldRendererId* out_username_id,
    autofill::FieldRendererId* out_password_id) {
  auto* pm_driver =
      password_manager::ContentPasswordManagerDriver::GetForRenderFrameHost(
          rfh);
  if (!pm_driver)
    return false;

  const bool has_target =
      !target_form_id.is_null() || !target_field_id.is_null();
  base::flat_set<autofill::FormRendererId> parsed_form_ids;

  if (auto* form_cache = password_manager_.GetPasswordFormCache()) {
    for (const auto& manager : form_cache->GetFormManagers()) {
      if (manager->GetDriver().get() != pm_driver)
        continue;
      const password_manager::PasswordForm* parsed =
          manager->GetParsedObservedForm();
      if (!parsed)
        continue;
      parsed_form_ids.insert(parsed->form_data.renderer_id());
      if (has_target) {
        if (!PasswordFormHasTarget(*parsed, target_form_id, target_field_id))
          continue;
        if (IsNewOrConfirmationPasswordTarget(*parsed, target_field_id) ||
            parsed->password_element_renderer_id.is_null()) {
          return false;
        }
      } else if (parsed->password_element_renderer_id.is_null()) {
        continue;
      }
      *out_username_id = parsed->username_element_renderer_id;
      *out_password_id = parsed->password_element_renderer_id;
      return true;
    }
  }

  // Fallback to the FormsSeen cache scoped to forms not yet parsed by
  // PasswordFormCache, or the originating form/field.
  if (auto* factory = AutofillDriverFactory::FromWebContents(web_contents())) {
    if (auto* af_driver = factory->DriverForFrame(rfh)) {
      if (has_target) {
        if (af_driver->FindLoginFieldsForForm(target_form_id, target_field_id,
                                              out_username_id,
                                              out_password_id)) {
          return true;
        }
      } else if (af_driver->FindLoginFields(out_username_id, out_password_id,
                                            parsed_form_ids)) {
        return true;
      }
    }
  }

  if (has_target && !fallback_password_id.is_null()) {
    *out_username_id = fallback_username_id;
    *out_password_id = fallback_password_id;
    return true;
  }
  return false;
}

void ElectronPasswordManagerClient::FillCredentialIntoVerifiedFrame(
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
    base::OnceCallback<void(bool, std::string)> callback) {
  content::RenderFrameHost* rfh = weak_doc.AsRenderFrameHostIfValid();
  if (!rfh || rfh->GetFrameTreeNodeId() != ftn_id ||
      web_contents()->IsBeingDestroyed()) {
    std::move(callback).Run(false, "no_login_form");
    return;
  }

  std::string current_origin;
  std::string gate_reason;
  if (!IsFrameEligibleForPasswordAutofill(rfh, &current_origin, &gate_reason)) {
    std::move(callback).Run(
        false, gate_reason.empty() ? "insecure_context" : gate_reason);
    return;
  }
  if (current_origin != expected_origin) {
    std::move(callback).Run(false, "origin_mismatch");
    return;
  }

  auto* pm_driver =
      password_manager::ContentPasswordManagerDriver::GetForRenderFrameHost(
          rfh);
  if (!pm_driver) {
    std::move(callback).Run(false, "no_login_form");
    return;
  }

  autofill::FieldRendererId username_id;
  autofill::FieldRendererId password_id;
  if (!ResolveLoginFieldsForFrame(rfh, target_form_id, target_field_id,
                                  fallback_username_id, fallback_password_id,
                                  &username_id, &password_id) ||
      password_id.is_null()) {
    std::move(callback).Run(false, "no_login_form");
    return;
  }

  if (!username_id.is_null() && !username.empty()) {
    pm_driver->FillField(
        username_id, base::UTF8ToUTF16(username),
        autofill::FieldPropertiesFlags::kAutofilledOnUserTrigger,
        base::DoNothing());
  }

  pm_driver->FillField(
      password_id, base::UTF8ToUTF16(password),
      autofill::FieldPropertiesFlags::kAutofilledOnUserTrigger,
      mojo::WrapCallbackWithDefaultInvokeIfNotRun(
          base::BindOnce(
              [](base::WeakPtr<ElectronPasswordManagerClient> self,
                 content::WeakDocumentPtr doc, content::FrameTreeNodeId node_id,
                 std::string expected_orig, std::string cred_id,
                 autofill::FieldRendererId pw_field_id, bool do_submit,
                 base::OnceCallback<void(bool, std::string)> cb, bool filled) {
                if (!filled) {
                  std::move(cb).Run(false, "no_login_form");
                  return;
                }
                if (self && !self->web_contents()->IsBeingDestroyed()) {
                  if (auto* st =
                          ElectronPasswordStore::FromBrowserContextIfExists(
                              self->web_contents()->GetBrowserContext())) {
                    st->MarkUsed(cred_id);
                  }
                  if (do_submit) {
                    content::RenderFrameHost* target_rfh =
                        doc.AsRenderFrameHostIfValid();
                    std::string current_origin;
                    if (target_rfh &&
                        target_rfh->GetFrameTreeNodeId() == node_id &&
                        self->IsFrameEligibleForPasswordAutofill(
                            target_rfh, &current_origin) &&
                        current_origin == expected_orig) {
                      base::ScopedClosureRunner suppressor;
                      if (auto* factory =
                              AutofillDriverFactory::FromWebContents(
                                  self->web_contents())) {
                        if (auto* af_driver =
                                factory->DriverForFrame(target_rfh)) {
                          suppressor = af_driver->SuppressPasswordSuggestions();
                        }
                      }
                      auto submitter = std::make_unique<mojo::AssociatedRemote<
                          mojom::ElectronPasswordSubmitter>>();
                      auto* submitter_ptr = submitter.get();
                      target_rfh->GetRemoteAssociatedInterfaces()->GetInterface(
                          submitter_ptr);
                      (*submitter_ptr)
                          ->SubmitField(
                              pw_field_id.value(),
                              mojo::WrapCallbackWithDefaultInvokeIfNotRun(
                                  base::BindOnce(
                                      [](std::unique_ptr<mojo::AssociatedRemote<
                                             mojom::ElectronPasswordSubmitter>>,
                                         base::ScopedClosureRunner,
                                         base::OnceCallback<void(
                                             bool, std::string)> done) {
                                        std::move(done).Run(true,
                                                            std::string());
                                      },
                                      std::move(submitter),
                                      std::move(suppressor), std::move(cb))));
                      return;
                    }
                  }
                }
                std::move(cb).Run(true, std::string());
              },
              weak_factory_.GetWeakPtr(), weak_doc, ftn_id, expected_origin,
              std::move(credential_id), password_id, submit,
              std::move(callback)),
          /*default_filled=*/false));
}

void ElectronPasswordManagerClient::FillSavedCredentialForFrame(
    content::RenderFrameHost* target_rfh,
    const std::string& credential_id,
    bool submit,
    base::OnceCallback<void(bool, std::string)> callback) {
  if (!target_rfh || !target_rfh->IsRenderFrameLive() ||
      web_contents()->IsBeingDestroyed()) {
    std::move(callback).Run(false, "no_login_form");
    return;
  }
  auto* store = ElectronPasswordStore::FromBrowserContextIfExists(
      web_contents()->GetBrowserContext());
  if (!store || !store->IsEnabled() || credential_id.empty()) {
    std::move(callback).Run(false, "not_found");
    return;
  }

  content::WeakDocumentPtr weak_doc = target_rfh->GetWeakDocumentPtr();
  content::FrameTreeNodeId ftn_id = target_rfh->GetFrameTreeNodeId();

  store->GetSecret(
      credential_id,
      base::BindOnce(
          [](base::WeakPtr<ElectronPasswordManagerClient> self,
             content::WeakDocumentPtr doc, content::FrameTreeNodeId node_id,
             std::string cred_id, bool do_submit,
             base::OnceCallback<void(bool, std::string)> cb,
             std::optional<CredentialSecret> secret) {
            if (!self || !secret || secret->summary.blocked_by_user) {
              std::move(cb).Run(false, "not_found");
              return;
            }
            self->FillCredentialIntoVerifiedFrame(
                doc, node_id, secret->summary.origin,
                autofill::FormRendererId(), autofill::FieldRendererId(),
                autofill::FieldRendererId(), autofill::FieldRendererId(),
                cred_id, secret->summary.username, secret->password, do_submit,
                std::move(cb));
          },
          weak_factory_.GetWeakPtr(), weak_doc, ftn_id, credential_id, submit,
          std::move(callback)));
}

void ElectronPasswordManagerClient::PromptUserToMovePasswordToAccount(
    std::unique_ptr<password_manager::PasswordFormManagerForUI> form_to_move) {}

void ElectronPasswordManagerClient::ShowManualFallbackForSaving(
    std::unique_ptr<password_manager::PasswordFormManagerForUI> form_to_save,
    bool has_generated_password,
    bool is_update) {}

void ElectronPasswordManagerClient::HideManualFallbackForSaving() {}

void ElectronPasswordManagerClient::FocusedInputChanged(
    password_manager::PasswordManagerDriver* driver,
    autofill::FieldRendererId focused_field_id,
    autofill::mojom::FocusedFieldType focused_field_type) {}

bool ElectronPasswordManagerClient::PromptUserToChooseCredentials(
    std::vector<std::unique_ptr<password_manager::PasswordForm>> local_forms,
    const url::Origin& origin,
    CredentialsCallback callback) {
  return false;
}

void ElectronPasswordManagerClient::NotifyUserAutoSignin(
    std::vector<std::unique_ptr<password_manager::PasswordForm>> local_forms,
    const url::Origin& origin) {}

void ElectronPasswordManagerClient::NotifyUserCouldBeAutoSignedIn(
    std::unique_ptr<password_manager::PasswordForm> form) {}

void ElectronPasswordManagerClient::NotifySuccessfulLoginWithExistingPassword(
    std::unique_ptr<password_manager::PasswordFormManagerForUI>
        submitted_manager) {}

void ElectronPasswordManagerClient::NotifyKeychainError() {}

bool ElectronPasswordManagerClient::IsPasswordChangeOngoing() {
  return false;
}

void ElectronPasswordManagerClient::NotifyStorePasswordCalled() {}

void ElectronPasswordManagerClient::AutomaticPasswordSave(
    std::unique_ptr<password_manager::PasswordFormManagerForUI>
        saved_form_manager,
    bool is_update_confirmation) {}

PrefService* ElectronPasswordManagerClient::GetPrefs() const {
  return static_cast<ElectronBrowserContext*>(
             web_contents()->GetBrowserContext())
      ->prefs();
}

metrics::ProfileMetricsService*
ElectronPasswordManagerClient::GetProfileMetricsService() {
  return &profile_metrics_service_;
}

PrefService* ElectronPasswordManagerClient::GetLocalStatePrefs() const {
  return g_browser_process ? g_browser_process->local_state() : nullptr;
}

const syncer::SyncService* ElectronPasswordManagerClient::GetSyncService()
    const {
  return nullptr;
}

affiliations::AffiliationService*
ElectronPasswordManagerClient::GetAffiliationService() {
  return nullptr;
}

password_manager::PasswordStoreInterface*
ElectronPasswordManagerClient::GetProfilePasswordStore() const {
  auto* store = ElectronPasswordStore::FromBrowserContextIfExists(
      web_contents()->GetBrowserContext());
  return store ? store->password_store() : nullptr;
}

password_manager::PasswordStoreInterface*
ElectronPasswordManagerClient::GetAccountPasswordStore() const {
  return nullptr;
}

password_manager::PasswordReuseManager*
ElectronPasswordManagerClient::GetPasswordReuseManager() const {
  return nullptr;
}

password_manager::PasswordChangeServiceInterface*
ElectronPasswordManagerClient::GetPasswordChangeService() const {
  return nullptr;
}

const password_manager::PasswordManagerInterface*
ElectronPasswordManagerClient::GetPasswordManager() const {
  return &password_manager_;
}

const password_manager::PasswordFeatureManager*
ElectronPasswordManagerClient::GetPasswordFeatureManager() const {
  return &password_feature_manager_;
}

password_manager::UndoPasswordChangeController*
ElectronPasswordManagerClient::GetUndoPasswordChangeController() {
  return &undo_password_change_controller_;
}

const GURL& ElectronPasswordManagerClient::GetLastCommittedURL() const {
  return web_contents()->GetLastCommittedURL();
}

url::Origin ElectronPasswordManagerClient::GetLastCommittedOrigin() const {
  if (auto* main_rfh = web_contents()->GetPrimaryMainFrame())
    return main_rfh->GetLastCommittedOrigin();
  return url::Origin();
}

const password_manager::CredentialsFilter*
ElectronPasswordManagerClient::GetStoreResultFilter() const {
  return &credentials_filter_;
}

#if BUILDFLAG(SAFE_BROWSING_AVAILABLE) || BUILDFLAG(IS_IOS)
safe_browsing::PasswordProtectionService*
ElectronPasswordManagerClient::GetPasswordProtectionService() const {
  return nullptr;
}
#endif

#if defined(ON_FOCUS_PING_ENABLED) && BUILDFLAG(SAFE_BROWSING_AVAILABLE)
void ElectronPasswordManagerClient::CheckSafeBrowsingReputation(
    const GURL& form_action,
    const GURL& frame_url) {}
#endif

ukm::SourceId ElectronPasswordManagerClient::GetUkmSourceId() {
  if (auto* main_rfh = web_contents()->GetPrimaryMainFrame())
    return main_rfh->GetPageUkmSourceId();
  return ukm::kInvalidSourceId;
}

password_manager::PasswordManagerMetricsRecorder*
ElectronPasswordManagerClient::GetMetricsRecorder() {
  return nullptr;
}

#if BUILDFLAG(IS_ANDROID)
password_manager::FirstCctPageLoadPasswordsUkmRecorder*
ElectronPasswordManagerClient::GetFirstCctPageLoadUkmRecorder() {
  return nullptr;
}

void ElectronPasswordManagerClient::PotentialSaveFormSubmitted() {}
#endif

signin::IdentityManager* ElectronPasswordManagerClient::GetIdentityManager() {
  return nullptr;
}

const signin::IdentityManager*
ElectronPasswordManagerClient::GetIdentityManager() const {
  return nullptr;
}

scoped_refptr<network::SharedURLLoaderFactory>
ElectronPasswordManagerClient::GetURLLoaderFactory() {
  return web_contents()
      ->GetBrowserContext()
      ->GetDefaultStoragePartition()
      ->GetURLLoaderFactoryForBrowserProcess();
}

bool ElectronPasswordManagerClient::IsIsolationForPasswordSitesEnabled() const {
  return false;
}

bool ElectronPasswordManagerClient::IsNewTabPage() const {
  return false;
}

#if BUILDFLAG(IS_WIN) || BUILDFLAG(IS_LINUX) || BUILDFLAG(IS_MAC) || \
    BUILDFLAG(IS_CHROMEOS)
void ElectronPasswordManagerClient::OpenPasswordDetailsBubble(
    const password_manager::PasswordForm& form) {}

void ElectronPasswordManagerClient::MaybeShowSavePasswordPrimingPromo(
    const url::Origin& origin) {}
#endif

#if !BUILDFLAG(IS_IOS)
std::unique_ptr<
    password_manager::PasswordCrossDomainConfirmationPopupController>
ElectronPasswordManagerClient::ShowCrossDomainConfirmationPopup(
    const gfx::RectF& element_bounds,
    base::i18n::TextDirection text_direction,
    const GURL& domain,
    const std::u16string& password_hostname,
    bool show_warning_text,
    base::OnceClosure confirmation_callback) {
  return nullptr;
}
#endif

}  // namespace electron::passwords

#endif  // BUILDFLAG(ENABLE_CHERRY_BROWSER_APIS)
