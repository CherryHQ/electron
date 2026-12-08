// Copyright (c) 2023 Microsoft, GmbH
// Use of this source code is governed by the MIT license that can be
// found in the LICENSE file.

#include "shell/browser/extensions/api/extension_action/extension_action_api.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "base/functional/bind.h"
#include "base/no_destructor.h"
#include "base/strings/string_number_conversions.h"
#include "base/strings/string_util.h"
#include "base/values.h"
#include "extensions/browser/extension_action.h"
#include "extensions/browser/extension_action_manager.h"
#include "extensions/browser/image_loader.h"
#include "extensions/common/extension.h"
#include "extensions/common/extension_resource.h"
#include "shell/browser/extensions/electron_extension_browser_host.h"
#include "shell/browser/extensions/electron_extension_tab_util.h"
#include "shell/common/color_util.h"
#include "third_party/skia/include/core/SkBitmap.h"
#include "third_party/skia/include/core/SkColor.h"
#include "third_party/skia/include/core/SkImageInfo.h"
#include "third_party/skia/include/core/SkPixmap.h"
#include "ui/gfx/geometry/size.h"
#include "ui/gfx/image/image.h"
#include "url/gurl.h"

namespace extensions {

namespace {

bool ValidateOptionalTabId(const base::DictValue* dict,
                           content::BrowserContext* browser_context,
                           int* out_tab_id,
                           std::string* error) {
  if (!dict || !dict->Find("tabId")) {
    *out_tab_id = ExtensionAction::kDefaultTabId;
    return true;
  }
  std::optional<int> tab_id = dict->FindInt("tabId");
  if (!tab_id || *tab_id < 0 || !GetElectronTabById(*tab_id, browser_context)) {
    *error = "No such tab";
    return false;
  }
  *out_tab_id = *tab_id;
  return true;
}

bool ValidateTabIdArg(const base::ListValue& args,
                      content::BrowserContext* browser_context,
                      int* out_tab_id,
                      std::string* error) {
  if (args.empty() || args[0].is_none()) {
    *out_tab_id = ExtensionAction::kDefaultTabId;
    return true;
  }
  if (args[0].is_int()) {
    int tab_id = args[0].GetInt();
    if (tab_id < 0 || !GetElectronTabById(tab_id, browser_context)) {
      *error = "No such tab";
      return false;
    }
    *out_tab_id = tab_id;
    return true;
  }
  if (const auto* dict = args[0].GetIfDict())
    return ValidateOptionalTabId(dict, browser_context, out_tab_id, error);
  *out_tab_id = ExtensionAction::kDefaultTabId;
  return true;
}

std::optional<SkColor> ParseSkColorValue(const base::Value* value,
                                         bool reject_zero_alpha) {
  if (!value)
    return std::nullopt;
  if (value->is_string()) {
    std::optional<SkColor> parsed = electron::ParseCSSColor(value->GetString());
    if (!parsed)
      return std::nullopt;
    if (reject_zero_alpha && SkColorGetA(*parsed) == 0)
      return std::nullopt;
    return *parsed;
  }
  if (const auto* list = value->GetIfList(); list && list->size() == 4) {
    std::array<int, 4> rgba = {-1, -1, -1, -1};
    for (size_t i = 0; i < 4; ++i) {
      if (!(*list)[i].is_int())
        return std::nullopt;
      rgba[i] = (*list)[i].GetInt();
      if (rgba[i] < 0 || rgba[i] > 255)
        return std::nullopt;
    }
    if (reject_zero_alpha && rgba[3] == 0)
      return std::nullopt;
    return SkColorSetARGB(rgba[3], rgba[0], rgba[1], rgba[2]);
  }
  return std::nullopt;
}

base::ListValue SkColorToRgbaList(SkColor color, bool has_color) {
  base::ListValue list;
  if (!has_color) {
    list.Append(0);
    list.Append(0);
    list.Append(0);
    list.Append(0);
    return list;
  }
  list.Append(static_cast<int>(SkColorGetR(color)));
  list.Append(static_cast<int>(SkColorGetG(color)));
  list.Append(static_cast<int>(SkColorGetB(color)));
  list.Append(static_cast<int>(SkColorGetA(color)));
  return list;
}

std::string PickBestPathFromDict(const base::DictValue& dict) {
  static constexpr const char* kPreferredSizes[] = {"32", "24", "48", "16",
                                                    "64", "128"};
  for (const char* size : kPreferredSizes) {
    if (const std::string* path = dict.FindString(size);
        path && !path->empty()) {
      return *path;
    }
  }
  for (auto [_, value] : dict) {
    if (value.is_string() && !value.GetString().empty())
      return value.GetString();
  }
  return {};
}

gfx::Image ImageDataDictToImage(const base::DictValue& image_data) {
  const base::DictValue* target = &image_data;
  if (!image_data.FindInt("width")) {
    const base::DictValue* best = nullptr;
    for (const char* size : {"32", "24", "48", "16", "64", "128"}) {
      if (const base::DictValue* nested = image_data.FindDict(size)) {
        best = nested;
        break;
      }
    }
    if (!best) {
      for (auto [_, value] : image_data) {
        if (value.is_dict()) {
          best = &value.GetDict();
          break;
        }
      }
    }
    if (!best)
      return gfx::Image();
    target = best;
  }

  int width = target->FindInt("width").value_or(0);
  int height = target->FindInt("height").value_or(0);
  const base::Value* data_val = target->Find("data");
  if (width <= 0 || height <= 0 || width > 128 || height > 128 || !data_val)
    return gfx::Image();

  std::vector<uint8_t> rgba;
  const size_t expected = static_cast<size_t>(width) * height * 4;
  if (data_val->is_blob()) {
    const auto& blob = data_val->GetBlob();
    if (blob.size() < expected)
      return gfx::Image();
    rgba.assign(blob.begin(), blob.begin() + expected);
  } else if (const auto* dict = data_val->GetIfDict()) {
    rgba.resize(expected);
    for (size_t i = 0; i < expected; ++i) {
      rgba[i] = static_cast<uint8_t>(std::clamp(
          dict->FindInt(base::NumberToString(i)).value_or(0), 0, 255));
    }
  } else if (const auto* list = data_val->GetIfList()) {
    if (list->size() < expected)
      return gfx::Image();
    rgba.resize(expected);
    for (size_t i = 0; i < expected; ++i) {
      rgba[i] = static_cast<uint8_t>(
          std::clamp((*list)[i].GetIfInt().value_or(0), 0, 255));
    }
  } else {
    return gfx::Image();
  }

  SkBitmap bitmap;
  bitmap.allocN32Pixels(width, height);
  SkImageInfo src_info = SkImageInfo::Make(width, height, kRGBA_8888_SkColorType,
                                           kUnpremul_SkAlphaType);
  if (!bitmap.writePixels(
          SkPixmap(src_info, rgba.data(), static_cast<size_t>(width) * 4), 0,
          0)) {
    return gfx::Image();
  }
  return gfx::Image::CreateFrom1xBitmap(bitmap);
}

}  // namespace

//
// ExtensionActionAPI::Observer
//

void ExtensionActionAPI::Observer::OnExtensionActionUpdated(
    ExtensionAction* extension_action,
    content::WebContents* web_contents,
    content::BrowserContext* browser_context) {}

void ExtensionActionAPI::Observer::OnExtensionActionAPIShuttingDown() {}

//
// ExtensionActionAPI
//

ExtensionActionAPI::ExtensionActionAPI(content::BrowserContext*) {}

// static
BrowserContextKeyedAPIFactory<ExtensionActionAPI>*
ExtensionActionAPI::GetFactoryInstance() {
  static base::NoDestructor<BrowserContextKeyedAPIFactory<ExtensionActionAPI>>
      instance;
  return instance.get();
}

// static
ExtensionActionAPI* ExtensionActionAPI::Get(content::BrowserContext* context) {
  return BrowserContextKeyedAPIFactory<ExtensionActionAPI>::Get(context);
}

void ExtensionActionAPI::Shutdown() {}

//
// ExtensionActionFunction
//

ExtensionActionFunction::ExtensionActionFunction() = default;

ExtensionFunction::ResponseAction ExtensionActionFunction::Run() {
  return RunExtensionAction();
}

ExtensionFunction::ResponseAction
ExtensionActionShowFunction::RunExtensionAction() {
  auto* host = ElectronExtensionBrowserHost::Get(browser_context());
  if (!host || !extension())
    return RespondNow(Error("Extension browser host unavailable"));
  int tab_id = ExtensionAction::kDefaultTabId;
  std::string err;
  if (!ValidateTabIdArg(args(), browser_context(), &tab_id, &err))
    return RespondNow(Error(std::move(err)));
  host->SetActionEnabled(extension(), tab_id, true);
  return RespondNow(NoArguments());
}

ExtensionFunction::ResponseAction
ExtensionActionHideFunction::RunExtensionAction() {
  auto* host = ElectronExtensionBrowserHost::Get(browser_context());
  if (!host || !extension())
    return RespondNow(Error("Extension browser host unavailable"));
  int tab_id = ExtensionAction::kDefaultTabId;
  std::string err;
  if (!ValidateTabIdArg(args(), browser_context(), &tab_id, &err))
    return RespondNow(Error(std::move(err)));
  host->SetActionEnabled(extension(), tab_id, false);
  return RespondNow(NoArguments());
}

ExtensionFunction::ResponseAction
ActionIsEnabledFunction::RunExtensionAction() {
  auto* host = ElectronExtensionBrowserHost::Get(browser_context());
  if (!host || !extension())
    return RespondNow(WithArguments(false));
  int tab_id = ExtensionAction::kDefaultTabId;
  std::string err;
  if (!ValidateTabIdArg(args(), browser_context(), &tab_id, &err))
    return RespondNow(Error(std::move(err)));
  bool enabled = host->GetActionState(extension(), tab_id).enabled;
  return RespondNow(WithArguments(enabled));
}

ExtensionFunction::ResponseAction
ExtensionActionSetIconFunction::RunExtensionAction() {
  auto* host = ElectronExtensionBrowserHost::Get(browser_context());
  if (!host || !extension() || args().empty() || !args()[0].is_dict())
    return RespondNow(Error("Invalid arguments for setIcon"));

  const base::DictValue& details = args()[0].GetDict();
  int tab_id = ExtensionAction::kDefaultTabId;
  std::string err;
  if (!ValidateOptionalTabId(&details, browser_context(), &tab_id, &err))
    return RespondNow(Error(std::move(err)));

  if (const base::Value* path_val = details.Find("path")) {
    std::string rel_path;
    if (path_val->is_string()) {
      rel_path = path_val->GetString();
    } else if (const auto* dict = path_val->GetIfDict()) {
      rel_path = PickBestPathFromDict(*dict);
    } else {
      return RespondNow(Error("Invalid icon path"));
    }
    if (rel_path.empty() || base::StartsWith(rel_path, "data:",
                                             base::CompareCase::INSENSITIVE_ASCII)) {
      return RespondNow(Error("Invalid icon path"));
    }
    std::string trimmed = rel_path;
    if (base::StartsWith(trimmed, "/"))
      trimmed.erase(0, 1);

    ExtensionResource resource = extension()->GetResource(trimmed);
    if (resource.empty())
      return RespondNow(Error("Icon path must be within extension directory"));

    auto* loader = ImageLoader::Get(browser_context());
    if (!loader)
      return RespondNow(Error("Image loader unavailable"));

    loader->LoadImageAsync(
        extension(), resource, gfx::Size(64, 64),
        base::BindOnce(
            [](scoped_refptr<ExtensionActionSetIconFunction> self,
               int tab_id,
               const gfx::Image& image) {
              if (image.IsEmpty()) {
                self->Respond(self->Error("Failed to decode icon image"));
                return;
              }
              if (auto* host = ElectronExtensionBrowserHost::Get(
                      self->browser_context())) {
                host->SetActionIcon(self->extension(), tab_id, image);
              }
              self->Respond(self->NoArguments());
            },
            base::WrapRefCounted(this), tab_id));
    return RespondLater();
  }

  if (const auto* image_data = details.FindDict("imageData")) {
    gfx::Image image = ImageDataDictToImage(*image_data);
    if (image.IsEmpty())
      return RespondNow(Error("Invalid imageData"));
    host->SetActionIcon(extension(), tab_id, image);
    return RespondNow(NoArguments());
  }

  return RespondNow(Error("Missing icon path or imageData"));
}

ExtensionFunction::ResponseAction
ExtensionActionOpenPopupFunction::RunExtensionAction() {
  auto* host = ElectronExtensionBrowserHost::Get(browser_context());
  if (!host || !extension())
    return RespondNow(WithArguments(""));
  std::string popup = host->GetActionState(extension(), -1).popup_url;
  return RespondNow(WithArguments(popup));
}

ExtensionFunction::ResponseAction
ExtensionActionSetTitleFunction::RunExtensionAction() {
  auto* host = ElectronExtensionBrowserHost::Get(browser_context());
  if (!host || !extension() || args().empty() || !args()[0].is_dict())
    return RespondNow(Error("Invalid arguments for setTitle"));
  const base::DictValue& details = args()[0].GetDict();
  int tab_id = ExtensionAction::kDefaultTabId;
  std::string err;
  if (!ValidateOptionalTabId(&details, browser_context(), &tab_id, &err))
    return RespondNow(Error(std::move(err)));
  const std::string* title = details.FindString("title");
  if (!title)
    return RespondNow(Error("Missing title"));
  host->SetActionTitle(extension(), tab_id, *title);
  return RespondNow(NoArguments());
}

ExtensionFunction::ResponseAction
ExtensionActionSetPopupFunction::RunExtensionAction() {
  auto* host = ElectronExtensionBrowserHost::Get(browser_context());
  if (!host || !extension() || args().empty() || !args()[0].is_dict())
    return RespondNow(Error("Invalid arguments for setPopup"));
  const base::DictValue& details = args()[0].GetDict();
  int tab_id = ExtensionAction::kDefaultTabId;
  std::string err;
  if (!ValidateOptionalTabId(&details, browser_context(), &tab_id, &err))
    return RespondNow(Error(std::move(err)));
  const std::string* popup = details.FindString("popup");
  if (!popup)
    return RespondNow(Error("Missing popup"));
  std::string resolved;
  if (!popup->empty()) {
    GURL url = extension()->GetResourceURL(*popup);
    if (!url.is_valid() || !extension()->origin().IsSameOriginWith(url))
      return RespondNow(Error("Popup URL must be within extension origin"));
    resolved = url.spec();
  }
  host->SetActionPopup(extension(), tab_id, resolved);
  return RespondNow(NoArguments());
}

ExtensionFunction::ResponseAction
ExtensionActionSetBadgeTextFunction::RunExtensionAction() {
  auto* host = ElectronExtensionBrowserHost::Get(browser_context());
  if (!host || !extension() || args().empty() || !args()[0].is_dict())
    return RespondNow(Error("Invalid arguments for setBadgeText"));
  const base::DictValue& details = args()[0].GetDict();
  int tab_id = ExtensionAction::kDefaultTabId;
  std::string err;
  if (!ValidateOptionalTabId(&details, browser_context(), &tab_id, &err))
    return RespondNow(Error(std::move(err)));
  const base::Value* text_val = details.Find("text");
  if (!text_val || text_val->is_none()) {
    host->SetActionBadgeText(
        extension(), tab_id,
        tab_id >= 0 ? std::nullopt : std::optional<std::string>(""));
  } else if (text_val->is_string()) {
    host->SetActionBadgeText(extension(), tab_id, text_val->GetString());
  } else {
    return RespondNow(Error("Invalid badge text"));
  }
  return RespondNow(NoArguments());
}

ExtensionFunction::ResponseAction
ExtensionActionSetBadgeBackgroundColorFunction::RunExtensionAction() {
  auto* host = ElectronExtensionBrowserHost::Get(browser_context());
  if (!host || !extension() || args().empty() || !args()[0].is_dict())
    return RespondNow(Error("Invalid arguments for setBadgeBackgroundColor"));
  const base::DictValue& details = args()[0].GetDict();
  int tab_id = ExtensionAction::kDefaultTabId;
  std::string err;
  if (!ValidateOptionalTabId(&details, browser_context(), &tab_id, &err))
    return RespondNow(Error(std::move(err)));
  auto color = ParseSkColorValue(details.Find("color"), /*reject_zero_alpha=*/false);
  if (!color)
    return RespondNow(Error("Invalid badge color"));
  host->SetActionBadgeBackgroundColor(extension(), tab_id, *color);
  return RespondNow(NoArguments());
}

ExtensionFunction::ResponseAction
ActionSetBadgeTextColorFunction::RunExtensionAction() {
  auto* host = ElectronExtensionBrowserHost::Get(browser_context());
  if (!host || !extension() || args().empty() || !args()[0].is_dict())
    return RespondNow(Error("Invalid arguments for setBadgeTextColor"));
  const base::DictValue& details = args()[0].GetDict();
  int tab_id = ExtensionAction::kDefaultTabId;
  std::string err;
  if (!ValidateOptionalTabId(&details, browser_context(), &tab_id, &err))
    return RespondNow(Error(std::move(err)));
  auto color = ParseSkColorValue(details.Find("color"), /*reject_zero_alpha=*/true);
  if (!color)
    return RespondNow(Error("Invalid badge text color"));
  host->SetActionBadgeTextColor(extension(), tab_id, *color);
  return RespondNow(NoArguments());
}

ExtensionFunction::ResponseAction
ExtensionActionGetTitleFunction::RunExtensionAction() {
  auto* host = ElectronExtensionBrowserHost::Get(browser_context());
  if (!host || !extension())
    return RespondNow(WithArguments(""));
  int tab_id = ExtensionAction::kDefaultTabId;
  std::string err;
  if (!ValidateTabIdArg(args(), browser_context(), &tab_id, &err))
    return RespondNow(Error(std::move(err)));
  return RespondNow(WithArguments(host->GetActionState(extension(), tab_id).title));
}

ExtensionFunction::ResponseAction
ExtensionActionGetPopupFunction::RunExtensionAction() {
  auto* host = ElectronExtensionBrowserHost::Get(browser_context());
  if (!host || !extension())
    return RespondNow(WithArguments(""));
  int tab_id = ExtensionAction::kDefaultTabId;
  std::string err;
  if (!ValidateTabIdArg(args(), browser_context(), &tab_id, &err))
    return RespondNow(Error(std::move(err)));
  return RespondNow(
      WithArguments(host->GetActionState(extension(), tab_id).popup_url));
}

ExtensionFunction::ResponseAction
ExtensionActionGetBadgeTextFunction::RunExtensionAction() {
  auto* host = ElectronExtensionBrowserHost::Get(browser_context());
  if (!host || !extension())
    return RespondNow(WithArguments(""));
  int tab_id = ExtensionAction::kDefaultTabId;
  std::string err;
  if (!ValidateTabIdArg(args(), browser_context(), &tab_id, &err))
    return RespondNow(Error(std::move(err)));
  return RespondNow(
      WithArguments(host->GetActionState(extension(), tab_id).badge_text));
}

ExtensionFunction::ResponseAction
ExtensionActionGetBadgeBackgroundColorFunction::RunExtensionAction() {
  if (!extension())
    return RespondNow(WithArguments(base::ListValue()));
  int tab_id = ExtensionAction::kDefaultTabId;
  std::string err;
  if (!ValidateTabIdArg(args(), browser_context(), &tab_id, &err))
    return RespondNow(Error(std::move(err)));
  auto* action_manager = ExtensionActionManager::Get(browser_context());
  ExtensionAction* action =
      action_manager ? action_manager->GetExtensionAction(*extension()) : nullptr;
  if (!action)
    return RespondNow(WithArguments(SkColorToRgbaList(0, false)));
  const bool has_color =
      action->HasBadgeBackgroundColor(tab_id) ||
      action->HasBadgeBackgroundColor(ExtensionAction::kDefaultTabId);
  return RespondNow(WithArguments(
      SkColorToRgbaList(action->GetBadgeBackgroundColor(tab_id), has_color)));
}

ExtensionFunction::ResponseAction
ActionGetBadgeTextColorFunction::RunExtensionAction() {
  if (!extension())
    return RespondNow(WithArguments(base::ListValue()));
  int tab_id = ExtensionAction::kDefaultTabId;
  std::string err;
  if (!ValidateTabIdArg(args(), browser_context(), &tab_id, &err))
    return RespondNow(Error(std::move(err)));
  auto* action_manager = ExtensionActionManager::Get(browser_context());
  ExtensionAction* action =
      action_manager ? action_manager->GetExtensionAction(*extension()) : nullptr;
  if (!action)
    return RespondNow(WithArguments(SkColorToRgbaList(0, false)));
  const bool has_color =
      action->HasBadgeTextColor(tab_id) ||
      action->HasBadgeTextColor(ExtensionAction::kDefaultTabId);
  return RespondNow(WithArguments(
      SkColorToRgbaList(action->GetBadgeTextColor(tab_id), has_color)));
}

ActionGetUserSettingsFunction::ActionGetUserSettingsFunction() = default;
ActionGetUserSettingsFunction::~ActionGetUserSettingsFunction() = default;

ExtensionFunction::ResponseAction ActionGetUserSettingsFunction::Run() {
  base::DictValue ui_settings;
  ui_settings.Set("isOnToolbar", true);
  return RespondNow(WithArguments(std::move(ui_settings)));
}

ExtensionFunction::ResponseAction
ActionOpenPopupFunction::RunExtensionAction() {
  auto* host = ElectronExtensionBrowserHost::Get(browser_context());
  if (!host || !extension())
    return RespondNow(Error("Extension browser host unavailable"));
  int tab_id = ExtensionAction::kDefaultTabId;
  std::string err;
  if (!ValidateTabIdArg(args(), browser_context(), &tab_id, &err))
    return RespondNow(Error(std::move(err)));
  std::string popup = host->GetActionState(extension(), tab_id).popup_url;
  if (popup.empty())
    return RespondNow(Error("No popup configured for this action"));
  return RespondNow(NoArguments());
}

}  // namespace extensions
