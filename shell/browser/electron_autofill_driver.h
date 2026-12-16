// Copyright (c) 2019 GitHub, Inc.
// Use of this source code is governed by the MIT license that can be
// found in the LICENSE file.

#ifndef ELECTRON_SHELL_BROWSER_ELECTRON_AUTOFILL_DRIVER_H_
#define ELECTRON_SHELL_BROWSER_ELECTRON_AUTOFILL_DRIVER_H_

#include <memory>
#include <optional>
#include <string>
#include <vector>

#if defined(TOOLKIT_VIEWS)
#include "shell/browser/ui/autofill_popup.h"
#endif

#include "base/containers/flat_set.h"
#include "base/functional/callback_helpers.h"
#include "base/memory/raw_ptr.h"
#include "base/memory/weak_ptr.h"
#include "base/time/time.h"
#include "electron/buildflags/buildflags.h"

#if BUILDFLAG(ENABLE_CHERRY_BROWSER_APIS)
#include "components/autofill/content/common/mojom/autofill_agent.mojom.h"  // nogncheck
#include "components/autofill/content/common/mojom/autofill_driver.mojom.h"  // nogncheck
#include "components/autofill/core/common/form_data.h"   // nogncheck
#include "components/autofill/core/common/unique_ids.h"  // nogncheck
#include "mojo/public/cpp/bindings/associated_receiver_set.h"
#include "mojo/public/cpp/bindings/associated_remote.h"
#else
#include "mojo/public/cpp/bindings/associated_receiver.h"
#include "shell/common/api/api.mojom.h"
#endif  // BUILDFLAG(ENABLE_CHERRY_BROWSER_APIS)

namespace mojo {
template <typename T>
class PendingAssociatedReceiver;
}  // namespace mojo

namespace content {
class RenderFrameHost;
}  // namespace content

namespace electron {

#if BUILDFLAG(ENABLE_CHERRY_BROWSER_APIS)

class AutofillDriver final : public autofill::mojom::AutofillDriver {
 public:
  explicit AutofillDriver(content::RenderFrameHost* render_frame_host);
  AutofillDriver(const AutofillDriver&) = delete;
  AutofillDriver& operator=(const AutofillDriver&) = delete;
  ~AutofillDriver() override;

  void BindPendingReceiver(
      mojo::PendingAssociatedReceiver<autofill::mojom::AutofillDriver>
          pending_receiver);

  void HideAutofillPopup();
  base::ScopedClosureRunner SuppressPasswordSuggestions();

  static bool IsNewPasswordField(const autofill::FormFieldData& field);
  static bool ExtractLoginFieldsFromForm(
      const autofill::FormData& form,
      autofill::FieldRendererId trigger_field_id,
      autofill::FieldRendererId* out_username_id,
      autofill::FieldRendererId* out_password_id);

  bool FindLoginFields(autofill::FieldRendererId* out_username_id,
                       autofill::FieldRendererId* out_password_id,
                       const base::flat_set<autofill::FormRendererId>&
                           excluded_form_ids = {}) const;
  bool FindLoginFieldsForForm(autofill::FormRendererId target_form_id,
                              autofill::FieldRendererId target_field_id,
                              autofill::FieldRendererId* out_username_id,
                              autofill::FieldRendererId* out_password_id) const;

  // autofill::mojom::AutofillDriver:
  void DidEndTextFieldEditing() override;
  void FocusOnNonFormField() override;
  void HidePopup() override;
  void SuppressAutomaticRefills(const autofill::FillId& fill_id) override;
  void RequestRefill(const autofill::FillId& fill_id) override;
  void AskForValuesToFill(
      const autofill::FormData& form,
      autofill::FieldRendererId field_id,
      const gfx::Rect& caret_bounds,
      autofill::AutofillSuggestionTriggerSource trigger_source,
      const std::optional<autofill::PasswordSuggestionRequest>&
          password_request) override;
  void DidAutofillForm(const autofill::FormData& form) override;
  void FocusOnFormField(const autofill::FormData& form,
                        autofill::FieldRendererId field_id) override;
  void FormsSeen(
      const std::vector<autofill::FormData>& updated_forms,
      const std::vector<autofill::FormRendererId>& removed_forms) override;
  void FormSubmitted(const autofill::FormData& form,
                     autofill::mojom::SubmissionSource source) override;
  void JavaScriptChangedAutofilledValue(
      const autofill::FormData& form,
      autofill::FieldRendererId field_id,
      const std::u16string& old_value) override;
  void SelectControlSelectionChanged(
      const autofill::FormData& form,
      autofill::FieldRendererId field_id) override;
  void SelectFieldOptionsDidChange(const autofill::FormData& form,
                                   autofill::FieldRendererId field_id) override;
  void CaretMovedInFormField(const autofill::FormData& form,
                             autofill::FieldRendererId field_id,
                             const gfx::Rect& caret_bounds) override;
  void TextFieldValueChanged(const autofill::FormData& form,
                             autofill::FieldRendererId field_id,
                             base::TimeTicks timestamp) override;
  void TextFieldDidScroll(const autofill::FormData& form,
                          autofill::FieldRendererId field_id) override;
  void FormWithEmailVerificationTokenSubmitted(
      const autofill::FormData& form,
      autofill::FieldRendererId email_field_id) override;
  void DidDetectJavaScriptAutofill(
      const autofill::FormData& form,
      autofill::FieldRendererId trigger_field_id,
      std::vector<autofill::mojom::JavaScriptFieldModificationPtr>
          field_modifications,
      base::TimeTicks detection_start_timestamp) override;

 private:
  const mojo::AssociatedRemote<autofill::mojom::AutofillAgent>&
  GetAutofillAgent();
  void ShowDatalistPopup(const autofill::FormFieldData& field);
  void MaybeShowPasswordSuggestions(const autofill::FormData& form,
                                    const autofill::FormFieldData& field,
                                    bool is_text_change);

  raw_ptr<content::RenderFrameHost> const render_frame_host_;

#if defined(TOOLKIT_VIEWS)
  std::unique_ptr<AutofillPopup> autofill_popup_;
#endif

  mojo::AssociatedReceiverSet<autofill::mojom::AutofillDriver> receivers_;
  mojo::AssociatedRemote<autofill::mojom::AutofillAgent> autofill_agent_;
  std::vector<autofill::FormData> cached_login_forms_;
  autofill::FieldRendererId last_suggested_field_id_;
  std::u16string last_suggested_value_;
  base::TimeTicks last_suggested_at_;
  int suppress_password_suggestions_count_ = 0;
  base::WeakPtrFactory<AutofillDriver> weak_factory_{this};
};

#else

class AutofillDriver : public mojom::ElectronAutofillDriver {
 public:
  explicit AutofillDriver(content::RenderFrameHost* render_frame_host);
  AutofillDriver(const AutofillDriver&) = delete;
  AutofillDriver& operator=(const AutofillDriver&) = delete;
  ~AutofillDriver() override;

  void BindPendingReceiver(
      mojo::PendingAssociatedReceiver<mojom::ElectronAutofillDriver>
          pending_receiver);

  // mojom::ElectronAutofillDriver
  void ShowAutofillPopup(const gfx::RectF& bounds,
                         const std::vector<std::u16string>& values,
                         const std::vector<std::u16string>& labels) override;
  void HideAutofillPopup() override;

 private:
  raw_ptr<content::RenderFrameHost> const render_frame_host_;

#if defined(TOOLKIT_VIEWS)
  std::unique_ptr<AutofillPopup> autofill_popup_;
#endif

  mojo::AssociatedReceiver<mojom::ElectronAutofillDriver> receiver_{this};
  base::WeakPtrFactory<AutofillDriver> weak_factory_{this};
};

#endif  // BUILDFLAG(ENABLE_CHERRY_BROWSER_APIS)

}  // namespace electron

#endif  // ELECTRON_SHELL_BROWSER_ELECTRON_AUTOFILL_DRIVER_H_
