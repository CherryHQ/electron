// Copyright (c) 2019 GitHub, Inc.
// Use of this source code is governed by the MIT license that can be
// found in the LICENSE file.

#include "shell/browser/electron_autofill_driver.h"

#include <algorithm>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "base/functional/bind.h"
#include "base/strings/string_split.h"
#include "base/strings/string_util.h"
#include "base/strings/utf_string_conversions.h"
#include "content/public/browser/render_frame_host.h"
#include "content/public/browser/render_widget_host_view.h"
#include "content/public/browser/web_contents.h"
#include "shell/browser/api/electron_api_web_contents.h"
#include "shell/browser/native_window.h"
#include "third_party/blink/public/common/associated_interfaces/associated_interface_provider.h"
#include "ui/gfx/geometry/rect_f.h"

#if BUILDFLAG(ENABLE_CHERRY_BROWSER_APIS)
#include "components/autofill/core/common/form_field_data.h"  // nogncheck
#include "shell/browser/passwords/electron_password_manager_client.h"  // nogncheck
#else
#include "shell/browser/javascript_environment.h"
#include "v8/include/v8-local-handle.h"
#endif  // BUILDFLAG(ENABLE_CHERRY_BROWSER_APIS)

namespace electron {

namespace {

bool ComputeRootPopupBounds(content::RenderFrameHost* rfh,
                            const gfx::RectF& bounds,
                            api::WebContents* web_contents,
                            gfx::RectF* out_bounds,
                            content::RenderFrameHost** out_embedder_rfh) {
  auto* frame_view = rfh ? rfh->GetView() : nullptr;
  if (!frame_view) {
    *out_bounds = bounds;
    if (out_embedder_rfh)
      *out_embedder_rfh = nullptr;
    return !bounds.IsEmpty();
  }

  gfx::RectF popup_bounds(bounds);
  popup_bounds.set_origin(
      frame_view->TransformPointToRootCoordSpaceF(popup_bounds.origin()));
  const gfx::Size frame_size = frame_view->GetViewBounds().size();
  const gfx::RectF frame_clip = gfx::BoundingRect(
      frame_view->TransformPointToRootCoordSpaceF(gfx::PointF()),
      frame_view->TransformPointToRootCoordSpaceF(
          gfx::PointF(frame_size.width(), frame_size.height())));
  popup_bounds.Intersect(frame_clip);
  if (popup_bounds.IsEmpty())
    return false;

  content::RenderFrameHost* embedder_frame_host = nullptr;
  if (auto* embedder = web_contents ? web_contents->embedder() : nullptr;
      embedder && embedder->web_contents() && web_contents->web_contents() &&
      web_contents->web_contents()->GetPrimaryMainFrame()) {
    auto* embedder_view =
        embedder->web_contents()->GetPrimaryMainFrame()->GetView();
    auto* view = web_contents->web_contents()->GetPrimaryMainFrame()->GetView();
    if (embedder_view && view) {
      auto offset = view->GetViewBounds().origin() -
                    embedder_view->GetViewBounds().origin();
      popup_bounds.Offset(offset);
      embedder_frame_host = embedder->web_contents()->GetPrimaryMainFrame();
    }
  }

  *out_bounds = popup_bounds;
  if (out_embedder_rfh)
    *out_embedder_rfh = embedder_frame_host;
  return true;
}

#if BUILDFLAG(ENABLE_CHERRY_BROWSER_APIS)
constexpr size_t kMaxCachedLoginForms = 32;
constexpr base::TimeDelta kDuplicateSuggestionWindow = base::Milliseconds(100);

bool IsPasswordField(const autofill::FormFieldData& field) {
  return field.form_control_type() == autofill::FormControlType::kInputPassword;
}

std::optional<size_t> FindFirstNewPasswordIndex(
    const autofill::FormData& form) {
  const auto& fields = form.fields();
  for (size_t i = 0; i < fields.size(); ++i) {
    if (IsPasswordField(fields[i]) &&
        AutofillDriver::IsNewPasswordField(fields[i])) {
      return i;
    }
  }
  return std::nullopt;
}

bool IsCurrentPasswordFieldInForm(
    const autofill::FormData& form,
    size_t index,
    std::optional<size_t> first_new_password_index) {
  const auto& fields = form.fields();
  if (index >= fields.size() || !IsPasswordField(fields[index]))
    return false;
  // Treat new-password and any subsequent unannotated confirmation password
  // inputs as non-current password fields.
  return !first_new_password_index.has_value() ||
         index < *first_new_password_index;
}

bool IsUsernameCandidateField(const autofill::FormFieldData& field) {
  auto type = field.form_control_type();
  return type == autofill::FormControlType::kInputText ||
         type == autofill::FormControlType::kInputEmail;
}

const autofill::FormFieldData* FindFieldById(const autofill::FormData& form,
                                             autofill::FieldRendererId id) {
  for (const auto& field : form.fields()) {
    if (field.renderer_id() == id)
      return &field;
  }
  return nullptr;
}

bool FormHasPasswordField(const autofill::FormData& form) {
  const std::optional<size_t> first_new_pw = FindFirstNewPasswordIndex(form);
  for (size_t i = 0; i < form.fields().size(); ++i) {
    if (IsCurrentPasswordFieldInForm(form, i, first_new_pw))
      return true;
  }
  return false;
}
#endif  // BUILDFLAG(ENABLE_CHERRY_BROWSER_APIS)

}  // namespace

AutofillDriver::AutofillDriver(content::RenderFrameHost* render_frame_host)
    : render_frame_host_(render_frame_host) {
#if defined(TOOLKIT_VIEWS)
  autofill_popup_ = std::make_unique<AutofillPopup>();
#endif
}

AutofillDriver::~AutofillDriver() = default;

void AutofillDriver::HideAutofillPopup() {
#if defined(TOOLKIT_VIEWS)
  if (autofill_popup_)
    autofill_popup_->Hide();
#endif
}

#if BUILDFLAG(ENABLE_CHERRY_BROWSER_APIS)

void AutofillDriver::BindPendingReceiver(
    mojo::PendingAssociatedReceiver<autofill::mojom::AutofillDriver>
        pending_receiver) {
  receivers_.Add(this, std::move(pending_receiver));
}

base::ScopedClosureRunner AutofillDriver::SuppressPasswordSuggestions() {
  ++suppress_password_suggestions_count_;
  return base::ScopedClosureRunner(base::BindOnce(
      [](base::WeakPtr<AutofillDriver> self) {
        if (self && self->suppress_password_suggestions_count_ > 0)
          --self->suppress_password_suggestions_count_;
      },
      weak_factory_.GetWeakPtr()));
}

const mojo::AssociatedRemote<autofill::mojom::AutofillAgent>&
AutofillDriver::GetAutofillAgent() {
  if (!autofill_agent_.is_bound() && render_frame_host_) {
    render_frame_host_->GetRemoteAssociatedInterfaces()->GetInterface(
        &autofill_agent_);
  }
  return autofill_agent_;
}

// static
bool AutofillDriver::IsNewPasswordField(const autofill::FormFieldData& field) {
  if (field.autocomplete_attribute().empty())
    return false;
  std::string lower = base::ToLowerASCII(field.autocomplete_attribute());
  for (std::string_view token : base::SplitStringPiece(
           lower, base::kWhitespaceASCII, base::TRIM_WHITESPACE,
           base::SPLIT_WANT_NONEMPTY)) {
    if (token == "new-password")
      return true;
  }
  return false;
}

// static
bool AutofillDriver::ExtractLoginFieldsFromForm(
    const autofill::FormData& form,
    autofill::FieldRendererId trigger_field_id,
    autofill::FieldRendererId* out_username_id,
    autofill::FieldRendererId* out_password_id) {
  const auto& fields = form.fields();
  if (fields.empty())
    return false;
  const std::optional<size_t> first_new_pw = FindFirstNewPasswordIndex(form);

  if (!trigger_field_id.is_null()) {
    for (size_t i = 0; i < fields.size(); ++i) {
      if (fields[i].renderer_id() != trigger_field_id)
        continue;
      if (IsPasswordField(fields[i])) {
        if (!IsCurrentPasswordFieldInForm(form, i, first_new_pw))
          return false;
        autofill::FieldRendererId candidate_user;
        for (size_t j = i; j > 0; --j) {
          if (IsUsernameCandidateField(fields[j - 1])) {
            candidate_user = fields[j - 1].renderer_id();
            break;
          }
        }
        *out_username_id = candidate_user;
        *out_password_id = fields[i].renderer_id();
        return true;
      }
      if (IsUsernameCandidateField(fields[i])) {
        for (size_t j = i + 1; j < fields.size(); ++j) {
          if (IsCurrentPasswordFieldInForm(form, j, first_new_pw)) {
            *out_username_id = fields[i].renderer_id();
            *out_password_id = fields[j].renderer_id();
            return true;
          }
        }
        for (size_t j = 0; j < fields.size(); ++j) {
          if (IsCurrentPasswordFieldInForm(form, j, first_new_pw)) {
            *out_username_id = fields[i].renderer_id();
            *out_password_id = fields[j].renderer_id();
            return true;
          }
        }
        return false;
      }
      break;
    }
  }

  autofill::FieldRendererId candidate_user;
  for (size_t i = 0; i < fields.size(); ++i) {
    if (IsUsernameCandidateField(fields[i])) {
      candidate_user = fields[i].renderer_id();
    } else if (IsCurrentPasswordFieldInForm(form, i, first_new_pw)) {
      *out_username_id = candidate_user;
      *out_password_id = fields[i].renderer_id();
      return true;
    }
  }
  return false;
}

bool AutofillDriver::FindLoginFields(
    autofill::FieldRendererId* out_username_id,
    autofill::FieldRendererId* out_password_id,
    const base::flat_set<autofill::FormRendererId>& excluded_form_ids) const {
  for (auto it = cached_login_forms_.rbegin(); it != cached_login_forms_.rend();
       ++it) {
    if (excluded_form_ids.contains(it->renderer_id()))
      continue;
    if (ExtractLoginFieldsFromForm(*it, autofill::FieldRendererId(),
                                   out_username_id, out_password_id)) {
      return true;
    }
  }
  return false;
}

bool AutofillDriver::FindLoginFieldsForForm(
    autofill::FormRendererId target_form_id,
    autofill::FieldRendererId target_field_id,
    autofill::FieldRendererId* out_username_id,
    autofill::FieldRendererId* out_password_id) const {
  if (!target_form_id.is_null()) {
    for (auto it = cached_login_forms_.rbegin();
         it != cached_login_forms_.rend(); ++it) {
      if (it->renderer_id() == target_form_id &&
          ExtractLoginFieldsFromForm(*it, target_field_id, out_username_id,
                                     out_password_id)) {
        return true;
      }
    }
  }
  if (!target_field_id.is_null()) {
    for (auto it = cached_login_forms_.rbegin();
         it != cached_login_forms_.rend(); ++it) {
      if (FindFieldById(*it, target_field_id) &&
          ExtractLoginFieldsFromForm(*it, target_field_id, out_username_id,
                                     out_password_id)) {
        return true;
      }
    }
  }
  return false;
}

void AutofillDriver::ShowDatalistPopup(const autofill::FormFieldData& field) {
  const auto& options = field.datalist_options();
  if (options.empty() || !render_frame_host_) {
    HideAutofillPopup();
    return;
  }

  auto* web_contents = api::WebContents::From(
      content::WebContents::FromRenderFrameHost(render_frame_host_));
  if (!web_contents)
    return;
  auto* owner_window = web_contents->owner_window();
  if (!owner_window)
    return;

  gfx::RectF popup_bounds;
  content::RenderFrameHost* embedder_frame_host = nullptr;
  if (!ComputeRootPopupBounds(render_frame_host_, field.bounds(), web_contents,
                              &popup_bounds, &embedder_frame_host)) {
    return;
  }

#if defined(TOOLKIT_VIEWS)
  std::vector<std::u16string> values;
  std::vector<std::u16string> labels;
  values.reserve(options.size());
  labels.reserve(options.size());
  for (const auto& opt : options) {
    values.push_back(opt.value);
    labels.push_back(opt.text);
  }
  auto* embedder = web_contents->embedder();
  bool osr =
      web_contents->IsOffScreen() || (embedder && embedder->IsOffScreen());
  autofill::FieldRendererId target_field_id = field.renderer_id();
  autofill_popup_->SetAcceptCallback(base::BindRepeating(
      [](base::WeakPtr<AutofillDriver> self, autofill::FieldRendererId fid,
         const std::u16string& val) {
        if (self)
          self->GetAutofillAgent()->AcceptDataListSuggestion(fid, val);
      },
      weak_factory_.GetWeakPtr(), target_field_id));
  autofill_popup_->CreateView(render_frame_host_, embedder_frame_host, osr,
                              owner_window->content_view(), popup_bounds);
  autofill_popup_->SetItems(values, labels);
#endif
}

void AutofillDriver::MaybeShowPasswordSuggestions(
    const autofill::FormData& form,
    const autofill::FormFieldData& field,
    bool is_text_change) {
  if (!render_frame_host_ || suppress_password_suggestions_count_ > 0)
    return;
  if (!FormHasPasswordField(form))
    return;

  const std::optional<size_t> first_new_pw = FindFirstNewPasswordIndex(form);
  size_t field_index = form.fields().size();
  for (size_t i = 0; i < form.fields().size(); ++i) {
    if (form.fields()[i].renderer_id() == field.renderer_id()) {
      field_index = i;
      break;
    }
  }

  std::string field_kind;
  if (IsCurrentPasswordFieldInForm(form, field_index, first_new_pw)) {
    field_kind = "password";
  } else if (!IsPasswordField(field) && IsUsernameCandidateField(field)) {
    field_kind = "username";
  } else {
    return;
  }

  const base::TimeTicks now = base::TimeTicks::Now();
  if (!is_text_change && field.renderer_id() == last_suggested_field_id_ &&
      field.value() == last_suggested_value_ &&
      (now - last_suggested_at_) < kDuplicateSuggestionWindow) {
    return;
  }
  last_suggested_field_id_ = field.renderer_id();
  last_suggested_value_ = field.value();
  last_suggested_at_ = now;

  content::WebContents* wc =
      content::WebContents::FromRenderFrameHost(render_frame_host_);
  if (!wc)
    return;
  auto* client = passwords::ElectronPasswordManagerClient::FromWebContents(wc);
  if (!client)
    return;
  api::WebContents* api_wc = api::WebContents::From(wc);
  gfx::RectF popup_bounds;
  if (!ComputeRootPopupBounds(render_frame_host_, field.bounds(), api_wc,
                              &popup_bounds, nullptr)) {
    popup_bounds = field.bounds();
  }

  client->ShowPasswordSuggestionsForField(
      render_frame_host_, form, field.renderer_id(), popup_bounds, field_kind,
      base::UTF16ToUTF8(field.value()));
}

void AutofillDriver::DidEndTextFieldEditing() {
  HideAutofillPopup();
}

void AutofillDriver::FocusOnNonFormField() {
  HideAutofillPopup();
}

void AutofillDriver::HidePopup() {
  HideAutofillPopup();
}

void AutofillDriver::SuppressAutomaticRefills(const autofill::FillId& fill_id) {
}

void AutofillDriver::RequestRefill(const autofill::FillId& fill_id) {}

void AutofillDriver::AskForValuesToFill(
    const autofill::FormData& form,
    autofill::FieldRendererId field_id,
    const gfx::Rect& caret_bounds,
    autofill::AutofillSuggestionTriggerSource trigger_source,
    const std::optional<autofill::PasswordSuggestionRequest>&
        password_request) {
  const autofill::FormFieldData* field = FindFieldById(form, field_id);
  if (!field)
    return;

  if (!field->datalist_options().empty()) {
    ShowDatalistPopup(*field);
    return;
  }

  const bool is_text_change =
      trigger_source ==
      autofill::AutofillSuggestionTriggerSource::kTextFieldValueChanged;
  if (password_request.has_value() || FormHasPasswordField(form)) {
    MaybeShowPasswordSuggestions(form, *field, is_text_change);
  }
}

void AutofillDriver::DidAutofillForm(const autofill::FormData& form) {}

void AutofillDriver::FocusOnFormField(const autofill::FormData& form,
                                      autofill::FieldRendererId field_id) {
  const autofill::FormFieldData* field = FindFieldById(form, field_id);
  if (!field)
    return;
  MaybeShowPasswordSuggestions(form, *field, /*is_text_change=*/false);
}

void AutofillDriver::FormsSeen(
    const std::vector<autofill::FormData>& updated_forms,
    const std::vector<autofill::FormRendererId>& removed_forms) {
  if (!removed_forms.empty()) {
    std::erase_if(cached_login_forms_, [&](const autofill::FormData& f) {
      return std::find(removed_forms.begin(), removed_forms.end(),
                       f.renderer_id()) != removed_forms.end();
    });
  }
  for (const auto& form : updated_forms) {
    std::erase_if(cached_login_forms_, [&](const autofill::FormData& f) {
      return f.renderer_id() == form.renderer_id();
    });
    if (!FormHasPasswordField(form))
      continue;
    if (cached_login_forms_.size() >= kMaxCachedLoginForms) {
      cached_login_forms_.erase(cached_login_forms_.begin());
    }
    cached_login_forms_.push_back(form);
  }
}

void AutofillDriver::FormSubmitted(const autofill::FormData& form,
                                   autofill::mojom::SubmissionSource source) {}

void AutofillDriver::JavaScriptChangedAutofilledValue(
    const autofill::FormData& form,
    autofill::FieldRendererId field_id,
    const std::u16string& old_value) {}

void AutofillDriver::SelectControlSelectionChanged(
    const autofill::FormData& form,
    autofill::FieldRendererId field_id) {}

void AutofillDriver::SelectFieldOptionsDidChange(
    const autofill::FormData& form,
    autofill::FieldRendererId field_id) {}

void AutofillDriver::CaretMovedInFormField(const autofill::FormData& form,
                                           autofill::FieldRendererId field_id,
                                           const gfx::Rect& caret_bounds) {}

void AutofillDriver::TextFieldValueChanged(const autofill::FormData& form,
                                           autofill::FieldRendererId field_id,
                                           base::TimeTicks timestamp) {}

void AutofillDriver::TextFieldDidScroll(const autofill::FormData& form,
                                        autofill::FieldRendererId field_id) {}

void AutofillDriver::FormWithEmailVerificationTokenSubmitted(
    const autofill::FormData& form,
    autofill::FieldRendererId email_field_id) {}

void AutofillDriver::DidDetectJavaScriptAutofill(
    const autofill::FormData& form,
    autofill::FieldRendererId trigger_field_id,
    std::vector<autofill::mojom::JavaScriptFieldModificationPtr>
        field_modifications,
    base::TimeTicks detection_start_timestamp) {}

#else

void AutofillDriver::BindPendingReceiver(
    mojo::PendingAssociatedReceiver<mojom::ElectronAutofillDriver>
        pending_receiver) {
  receiver_.reset();
  receiver_.Bind(std::move(pending_receiver));
}

void AutofillDriver::ShowAutofillPopup(
    const gfx::RectF& bounds,
    const std::vector<std::u16string>& values,
    const std::vector<std::u16string>& labels) {
  if (values.empty() || values.size() != labels.size()) {
    HideAutofillPopup();
    return;
  }

  auto* web_contents = api::WebContents::From(
      content::WebContents::FromRenderFrameHost(render_frame_host_));
  if (!web_contents)
    return;

  auto* owner_window = web_contents->owner_window();
  if (!owner_window)
    return;

  auto* frame_view = render_frame_host_->GetView();
  if (!frame_view)
    return;

  gfx::RectF popup_bounds;
  content::RenderFrameHost* embedder_frame_host = nullptr;
  if (!ComputeRootPopupBounds(render_frame_host_, bounds, web_contents,
                              &popup_bounds, &embedder_frame_host)) {
    return;
  }

#if defined(TOOLKIT_VIEWS)
  auto* embedder = web_contents->embedder();
  bool osr =
      web_contents->IsOffScreen() || (embedder && embedder->IsOffScreen());
  autofill_popup_->CreateView(render_frame_host_, embedder_frame_host, osr,
                              owner_window->content_view(), popup_bounds);
  autofill_popup_->SetItems(values, labels);
#endif
}

#endif  // BUILDFLAG(ENABLE_CHERRY_BROWSER_APIS)

}  // namespace electron
