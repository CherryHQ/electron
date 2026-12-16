// Copyright (c) 2026 Cherry Studio.
// Use of this source code is governed by the MIT license that can be
// found in the LICENSE file.

#include "shell/common/gin_converters/browser_apis_converter.h"

#include <cmath>
#include <limits>
#include <utility>

#include "base/files/file_path.h"
#include "net/cert/x509_certificate.h"
#include "shell/common/gin_converters/file_path_converter.h"
#include "shell/common/gin_converters/gurl_converter.h"
#include "shell/common/gin_converters/net_converter.h"
#include "shell/common/gin_converters/std_converter.h"
#include "shell/common/gin_helper/dictionary.h"

namespace electron::browser_apis {

namespace {

constexpr double kMaxSafeJsInteger = 9007199254740991.0;

template <typename T>
bool GetOptionalDefinedField(const gin_helper::Dictionary& dict,
                             v8::Isolate* isolate,
                             std::string_view key,
                             bool* present,
                             T* out) {
  *present = false;
  v8::Local<v8::Value> val;
  if (!dict.Get(key, &val) || val->IsUndefined())
    return true;
  *present = true;
  return gin::ConvertFromV8(isolate, val, out);
}

}  // namespace

bool IsValidAbsoluteSavePath(const base::FilePath& path) {
  if (path.empty() || !path.IsAbsolute() || path.ReferencesParent() ||
      path.EndsWithSeparator()) {
    return false;
  }
  const auto base_name = path.BaseName().value();
  if (base_name.empty() || base_name == base::FilePath::kCurrentDirectory ||
      base_name == base::FilePath::kParentDirectory || path.DirName() == path) {
    return false;
  }
  return !path.AddExtensionASCII(".crdownload").empty();
}

bool IsValidMaxBytes(double value) {
  return std::isfinite(value) && value >= 1.0 && value <= kMaxSafeJsInteger &&
         std::trunc(value) == value;
}

SecurityStateInfo::SecurityStateInfo() = default;
SecurityStateInfo::SecurityStateInfo(const SecurityStateInfo&) = default;
SecurityStateInfo& SecurityStateInfo::operator=(const SecurityStateInfo&) =
    default;
SecurityStateInfo::SecurityStateInfo(SecurityStateInfo&&) = default;
SecurityStateInfo& SecurityStateInfo::operator=(SecurityStateInfo&&) = default;
SecurityStateInfo::~SecurityStateInfo() = default;

NavigationSafetyDetails::NavigationSafetyDetails() = default;
NavigationSafetyDetails::NavigationSafetyDetails(
    const NavigationSafetyDetails&) = default;
NavigationSafetyDetails& NavigationSafetyDetails::operator=(
    const NavigationSafetyDetails&) = default;
NavigationSafetyDetails::NavigationSafetyDetails(NavigationSafetyDetails&&) =
    default;
NavigationSafetyDetails& NavigationSafetyDetails::operator=(
    NavigationSafetyDetails&&) = default;
NavigationSafetyDetails::~NavigationSafetyDetails() = default;

NavigationSafetyDecision::NavigationSafetyDecision() = default;
NavigationSafetyDecision::NavigationSafetyDecision(
    const NavigationSafetyDecision&) = default;
NavigationSafetyDecision& NavigationSafetyDecision::operator=(
    const NavigationSafetyDecision&) = default;
NavigationSafetyDecision::NavigationSafetyDecision(NavigationSafetyDecision&&) =
    default;
NavigationSafetyDecision& NavigationSafetyDecision::operator=(
    NavigationSafetyDecision&&) = default;
NavigationSafetyDecision::~NavigationSafetyDecision() = default;

DownloadPolicyDetails::DownloadPolicyDetails() = default;
DownloadPolicyDetails::DownloadPolicyDetails(const DownloadPolicyDetails&) =
    default;
DownloadPolicyDetails& DownloadPolicyDetails::operator=(
    const DownloadPolicyDetails&) = default;
DownloadPolicyDetails::DownloadPolicyDetails(DownloadPolicyDetails&&) = default;
DownloadPolicyDetails& DownloadPolicyDetails::operator=(
    DownloadPolicyDetails&&) = default;
DownloadPolicyDetails::~DownloadPolicyDetails() = default;

DownloadPolicyDecision::DownloadPolicyDecision() = default;
DownloadPolicyDecision::DownloadPolicyDecision(const DownloadPolicyDecision&) =
    default;
DownloadPolicyDecision& DownloadPolicyDecision::operator=(
    const DownloadPolicyDecision&) = default;
DownloadPolicyDecision::DownloadPolicyDecision(DownloadPolicyDecision&&) =
    default;
DownloadPolicyDecision& DownloadPolicyDecision::operator=(
    DownloadPolicyDecision&&) = default;
DownloadPolicyDecision::~DownloadPolicyDecision() = default;

HistoryItemInfo::HistoryItemInfo() = default;
HistoryItemInfo::HistoryItemInfo(const HistoryItemInfo&) = default;
HistoryItemInfo& HistoryItemInfo::operator=(const HistoryItemInfo&) = default;
HistoryItemInfo::HistoryItemInfo(HistoryItemInfo&&) = default;
HistoryItemInfo& HistoryItemInfo::operator=(HistoryItemInfo&&) = default;
HistoryItemInfo::~HistoryItemInfo() = default;

HistoryVisitInfo::HistoryVisitInfo() = default;
HistoryVisitInfo::HistoryVisitInfo(const HistoryVisitInfo&) = default;
HistoryVisitInfo& HistoryVisitInfo::operator=(const HistoryVisitInfo&) =
    default;
HistoryVisitInfo::HistoryVisitInfo(HistoryVisitInfo&&) = default;
HistoryVisitInfo& HistoryVisitInfo::operator=(HistoryVisitInfo&&) = default;
HistoryVisitInfo::~HistoryVisitInfo() = default;

HistoryQueryOptions::HistoryQueryOptions() = default;
HistoryQueryOptions::HistoryQueryOptions(const HistoryQueryOptions&) = default;
HistoryQueryOptions& HistoryQueryOptions::operator=(
    const HistoryQueryOptions&) = default;
HistoryQueryOptions::HistoryQueryOptions(HistoryQueryOptions&&) = default;
HistoryQueryOptions& HistoryQueryOptions::operator=(HistoryQueryOptions&&) =
    default;
HistoryQueryOptions::~HistoryQueryOptions() = default;

HistoryAddUrlOptions::HistoryAddUrlOptions() = default;
HistoryAddUrlOptions::HistoryAddUrlOptions(const HistoryAddUrlOptions&) =
    default;
HistoryAddUrlOptions& HistoryAddUrlOptions::operator=(
    const HistoryAddUrlOptions&) = default;
HistoryAddUrlOptions::HistoryAddUrlOptions(HistoryAddUrlOptions&&) = default;
HistoryAddUrlOptions& HistoryAddUrlOptions::operator=(HistoryAddUrlOptions&&) =
    default;
HistoryAddUrlOptions::~HistoryAddUrlOptions() = default;

HistoryVisitRemovedInfo::HistoryVisitRemovedInfo() = default;
HistoryVisitRemovedInfo::HistoryVisitRemovedInfo(
    const HistoryVisitRemovedInfo&) = default;
HistoryVisitRemovedInfo& HistoryVisitRemovedInfo::operator=(
    const HistoryVisitRemovedInfo&) = default;
HistoryVisitRemovedInfo::HistoryVisitRemovedInfo(HistoryVisitRemovedInfo&&) =
    default;
HistoryVisitRemovedInfo& HistoryVisitRemovedInfo::operator=(
    HistoryVisitRemovedInfo&&) = default;
HistoryVisitRemovedInfo::~HistoryVisitRemovedInfo() = default;

FillCredentialResult::FillCredentialResult() = default;
FillCredentialResult::FillCredentialResult(bool filled, std::string reason)
    : filled(filled), reason(std::move(reason)) {}
FillCredentialResult::FillCredentialResult(const FillCredentialResult&) =
    default;
FillCredentialResult& FillCredentialResult::operator=(
    const FillCredentialResult&) = default;
FillCredentialResult::FillCredentialResult(FillCredentialResult&&) = default;
FillCredentialResult& FillCredentialResult::operator=(FillCredentialResult&&) =
    default;
FillCredentialResult::~FillCredentialResult() = default;

std::string PageTransitionToString(ui::PageTransition transition) {
  switch (ui::PageTransitionStripQualifier(transition)) {
    case ui::PAGE_TRANSITION_TYPED:
      return "typed";
    case ui::PAGE_TRANSITION_AUTO_BOOKMARK:
      return "auto_bookmark";
    case ui::PAGE_TRANSITION_AUTO_SUBFRAME:
      return "auto_subframe";
    case ui::PAGE_TRANSITION_MANUAL_SUBFRAME:
      return "manual_subframe";
    case ui::PAGE_TRANSITION_GENERATED:
      return "generated";
    case ui::PAGE_TRANSITION_AUTO_TOPLEVEL:
      return "auto_toplevel";
    case ui::PAGE_TRANSITION_FORM_SUBMIT:
      return "form_submit";
    case ui::PAGE_TRANSITION_RELOAD:
      return "reload";
    case ui::PAGE_TRANSITION_KEYWORD:
      return "keyword";
    case ui::PAGE_TRANSITION_KEYWORD_GENERATED:
      return "keyword_generated";
    case ui::PAGE_TRANSITION_LINK:
    default:
      return "link";
  }
}

ui::PageTransition StringToPageTransition(std::string_view transition) {
  if (transition == "typed")
    return ui::PAGE_TRANSITION_TYPED;
  if (transition == "imported")
    return ui::PAGE_TRANSITION_AUTO_BOOKMARK;
  if (transition == "form_submit")
    return ui::PAGE_TRANSITION_FORM_SUBMIT;
  if (transition == "reload")
    return ui::PAGE_TRANSITION_RELOAD;
  return ui::PAGE_TRANSITION_LINK;
}

}  // namespace electron::browser_apis

namespace gin {

v8::Local<v8::Value> Converter<security_state::SecurityLevel>::ToV8(
    v8::Isolate* isolate,
    security_state::SecurityLevel val) {
  switch (val) {
    case security_state::SECURE:
      return StringToV8(isolate, "secure");
    case security_state::WARNING:
      return StringToV8(isolate, "warning");
    case security_state::DANGEROUS:
      return StringToV8(isolate, "dangerous");
    case security_state::NONE:
    default:
      return StringToV8(isolate, "none");
  }
}

v8::Local<v8::Value> Converter<security_state::MaliciousContentStatus>::ToV8(
    v8::Isolate* isolate,
    security_state::MaliciousContentStatus val) {
  switch (val) {
    case security_state::MALICIOUS_CONTENT_STATUS_MALWARE:
      return StringToV8(isolate, "malware");
    case security_state::MALICIOUS_CONTENT_STATUS_SOCIAL_ENGINEERING:
      return StringToV8(isolate, "phishing");
    case security_state::MALICIOUS_CONTENT_STATUS_UNWANTED_SOFTWARE:
      return StringToV8(isolate, "unwanted");
    case security_state::MALICIOUS_CONTENT_STATUS_BILLING:
      return StringToV8(isolate, "billing");
    case security_state::MALICIOUS_CONTENT_STATUS_NONE:
    default:
      return StringToV8(isolate, "none");
  }
}

v8::Local<v8::Value> Converter<download::DownloadDangerType>::ToV8(
    v8::Isolate* isolate,
    download::DownloadDangerType val) {
  switch (val) {
    case download::DOWNLOAD_DANGER_TYPE_NOT_DANGEROUS:
      return StringToV8(isolate, "not-dangerous");
    case download::DOWNLOAD_DANGER_TYPE_DANGEROUS_FILE:
      return StringToV8(isolate, "dangerous-file");
    case download::DOWNLOAD_DANGER_TYPE_DANGEROUS_URL:
      return StringToV8(isolate, "dangerous-url");
    case download::DOWNLOAD_DANGER_TYPE_DANGEROUS_CONTENT:
      return StringToV8(isolate, "dangerous-content");
    case download::DOWNLOAD_DANGER_TYPE_MAYBE_DANGEROUS_CONTENT:
      return StringToV8(isolate, "maybe-dangerous-content");
    case download::DOWNLOAD_DANGER_TYPE_UNCOMMON_CONTENT:
      return StringToV8(isolate, "uncommon-content");
    case download::DOWNLOAD_DANGER_TYPE_USER_VALIDATED:
      return StringToV8(isolate, "user-validated");
    case download::DOWNLOAD_DANGER_TYPE_DANGEROUS_HOST:
      return StringToV8(isolate, "dangerous-host");
    case download::DOWNLOAD_DANGER_TYPE_POTENTIALLY_UNWANTED:
      return StringToV8(isolate, "potentially-unwanted");
    case download::DOWNLOAD_DANGER_TYPE_ALLOWLISTED_BY_POLICY:
      return StringToV8(isolate, "allowlisted-by-policy");
    case download::DOWNLOAD_DANGER_TYPE_ASYNC_SCANNING:
      return StringToV8(isolate, "async-scanning");
    case download::DOWNLOAD_DANGER_TYPE_BLOCKED_PASSWORD_PROTECTED:
      return StringToV8(isolate, "blocked-password-protected");
    case download::DOWNLOAD_DANGER_TYPE_BLOCKED_TOO_LARGE:
      return StringToV8(isolate, "blocked-too-large");
    case download::DOWNLOAD_DANGER_TYPE_SENSITIVE_CONTENT_WARNING:
      return StringToV8(isolate, "sensitive-content-warning");
    case download::DOWNLOAD_DANGER_TYPE_SENSITIVE_CONTENT_BLOCK:
      return StringToV8(isolate, "sensitive-content-block");
    case download::DOWNLOAD_DANGER_TYPE_DEEP_SCANNED_SAFE:
      return StringToV8(isolate, "deep-scanned-safe");
    case download::DOWNLOAD_DANGER_TYPE_DEEP_SCANNED_OPENED_DANGEROUS:
      return StringToV8(isolate, "deep-scanned-opened-dangerous");
    case download::DOWNLOAD_DANGER_TYPE_PROMPT_FOR_SCANNING:
      return StringToV8(isolate, "prompt-for-scanning");
    case download::DOWNLOAD_DANGER_TYPE_DANGEROUS_ACCOUNT_COMPROMISE:
      return StringToV8(isolate, "dangerous-account-compromise");
    default:
      return StringToV8(isolate, "unknown");
  }
}

v8::Local<v8::Value>
Converter<download::DownloadItem::InsecureDownloadStatus>::ToV8(
    v8::Isolate* isolate,
    download::DownloadItem::InsecureDownloadStatus val) {
  switch (val) {
    case download::DownloadItem::InsecureDownloadStatus::SAFE:
      return StringToV8(isolate, "safe");
    case download::DownloadItem::InsecureDownloadStatus::BLOCK:
      return StringToV8(isolate, "block");
    case download::DownloadItem::InsecureDownloadStatus::WARN:
      return StringToV8(isolate, "warn");
    case download::DownloadItem::InsecureDownloadStatus::SILENT_BLOCK:
      return StringToV8(isolate, "silent-block");
    case download::DownloadItem::InsecureDownloadStatus::VALIDATED:
      return StringToV8(isolate, "validated");
    case download::DownloadItem::InsecureDownloadStatus::UNKNOWN:
    default:
      return StringToV8(isolate, "unknown");
  }
}

v8::Local<v8::Value> Converter<download::DownloadItem::TargetDisposition>::ToV8(
    v8::Isolate* isolate,
    download::DownloadItem::TargetDisposition val) {
  switch (val) {
    case download::DownloadItem::TARGET_DISPOSITION_PROMPT:
      return StringToV8(isolate, "prompt");
    case download::DownloadItem::TARGET_DISPOSITION_OVERWRITE:
    default:
      return StringToV8(isolate, "overwrite");
  }
}

v8::Local<v8::Value> Converter<electron::browser_apis::SecurityStateInfo>::ToV8(
    v8::Isolate* isolate,
    const electron::browser_apis::SecurityStateInfo& val) {
  auto dict = gin_helper::Dictionary::CreateEmpty(isolate);
  dict.Set("level", val.level);
  dict.Set("schemeIsCryptographic", val.scheme_is_cryptographic);
  dict.Set("certStatus", val.cert_status);
  dict.Set("displayedMixedContent", val.displayed_mixed_content);
  dict.Set("ranMixedContent", val.ran_mixed_content);
  dict.Set("maliciousContentStatus", val.malicious_content_status);
  if (val.certificate)
    dict.Set("certificate", val.certificate);
  return ConvertToV8(isolate, dict);
}

v8::Local<v8::Value>
Converter<electron::browser_apis::NavigationSafetyDetails>::ToV8(
    v8::Isolate* isolate,
    const electron::browser_apis::NavigationSafetyDetails& val) {
  auto dict = gin_helper::Dictionary::CreateEmpty(isolate);
  dict.Set("url", val.url);
  dict.Set("redirectChain", val.redirect_chain);
  dict.Set("webContentsId", val.web_contents_id);
  dict.Set("isMainFrame", val.is_main_frame);
  if (val.initiator_origin)
    dict.Set("initiatorOrigin", *val.initiator_origin);
  return ConvertToV8(isolate, dict);
}

bool Converter<electron::browser_apis::NavigationSafetyDecision>::FromV8(
    v8::Isolate* isolate,
    v8::Local<v8::Value> val,
    electron::browser_apis::NavigationSafetyDecision* out) {
  gin_helper::Dictionary dict;
  if (!ConvertFromV8(isolate, val, &dict))
    return false;
  if (!dict.Get("action", &out->action))
    return false;
  if (out->action != "allow" && out->action != "block" && out->action != "warn")
    return false;
  std::string threat_type;
  if (dict.Get("threatType", &threat_type) && !threat_type.empty())
    out->threat_type = threat_type;
  return true;
}

v8::Local<v8::Value>
Converter<electron::browser_apis::DownloadPolicyDetails>::ToV8(
    v8::Isolate* isolate,
    const electron::browser_apis::DownloadPolicyDetails& val) {
  auto dict = gin_helper::Dictionary::CreateEmpty(isolate);
  dict.Set("guid", val.guid);
  dict.Set("url", val.url);
  dict.Set("urlChain", val.url_chain);
  dict.Set("suggestedFilename", val.suggested_filename);
  dict.Set("mimeType", val.mime_type);
  dict.Set("totalBytes", val.total_bytes);
  if (val.web_contents_id)
    dict.Set("webContentsId", *val.web_contents_id);
  dict.Set("dangerType", val.danger_type);
  dict.Set("insecureStatus", val.insecure_status);
  return ConvertToV8(isolate, dict);
}

bool Converter<electron::browser_apis::DownloadPolicyDecision>::FromV8(
    v8::Isolate* isolate,
    v8::Local<v8::Value> val,
    electron::browser_apis::DownloadPolicyDecision* out) {
  gin_helper::Dictionary dict;
  if (!ConvertFromV8(isolate, val, &dict))
    return false;
  if (!dict.Get("action", &out->action))
    return false;
  if (out->action != "allow" && out->action != "prompt" &&
      out->action != "cancel") {
    return false;
  }
  bool has_save_path = false;
  base::FilePath save_path;
  if (!electron::browser_apis::GetOptionalDefinedField(
          dict, isolate, "savePath", &has_save_path, &save_path)) {
    return false;
  }
  if (has_save_path) {
    if (!electron::browser_apis::IsValidAbsoluteSavePath(save_path))
      return false;
    out->save_path = std::move(save_path);
  }
  bool has_default_path = false;
  base::FilePath default_path;
  if (!electron::browser_apis::GetOptionalDefinedField(
          dict, isolate, "defaultPath", &has_default_path, &default_path)) {
    return false;
  }
  if (has_default_path) {
    if (default_path.empty() || default_path.ReferencesParent())
      return false;
    out->default_path = std::move(default_path);
  }
  bool has_max_bytes = false;
  double max_bytes_double = 0;
  if (!electron::browser_apis::GetOptionalDefinedField(
          dict, isolate, "maxBytes", &has_max_bytes, &max_bytes_double)) {
    return false;
  }
  if (has_max_bytes) {
    if (!electron::browser_apis::IsValidMaxBytes(max_bytes_double))
      return false;
    out->max_bytes = static_cast<int64_t>(max_bytes_double);
  }
  std::string reason;
  if (dict.Get("reason", &reason) && !reason.empty())
    out->reason = reason;
  return true;
}

v8::Local<v8::Value> Converter<electron::browser_apis::HistoryItemInfo>::ToV8(
    v8::Isolate* isolate,
    const electron::browser_apis::HistoryItemInfo& val) {
  auto dict = gin_helper::Dictionary::CreateEmpty(isolate);
  dict.Set("id", val.id);
  dict.Set("url", val.url);
  dict.Set("title", val.title);
  dict.Set("lastVisitTime", val.last_visit_time);
  dict.Set("visitCount", val.visit_count);
  dict.Set("typedCount", val.typed_count);
  return ConvertToV8(isolate, dict);
}

v8::Local<v8::Value> Converter<electron::browser_apis::HistoryVisitInfo>::ToV8(
    v8::Isolate* isolate,
    const electron::browser_apis::HistoryVisitInfo& val) {
  auto dict = gin_helper::Dictionary::CreateEmpty(isolate);
  dict.Set("visitId", val.visit_id);
  dict.Set("visitTime", val.visit_time);
  dict.Set("transition", val.transition);
  if (val.referring_visit_id)
    dict.Set("referringVisitId", *val.referring_visit_id);
  return ConvertToV8(isolate, dict);
}

bool Converter<electron::browser_apis::HistoryQueryOptions>::FromV8(
    v8::Isolate* isolate,
    v8::Local<v8::Value> val,
    electron::browser_apis::HistoryQueryOptions* out) {
  if (val->IsUndefined() || val->IsNull())
    return true;
  gin_helper::Dictionary dict;
  if (!ConvertFromV8(isolate, val, &dict))
    return false;
  dict.Get("text", &out->text);
  bool has_start = false;
  double start_ms = 0;
  if (!electron::browser_apis::GetOptionalDefinedField(
          dict, isolate, "startTime", &has_start, &start_ms)) {
    return false;
  }
  if (has_start) {
    if (!std::isfinite(start_ms) || start_ms < 0)
      return false;
    out->start_time = base::Time::FromMillisecondsSinceUnixEpoch(start_ms);
  }
  bool has_end = false;
  double end_ms = 0;
  if (!electron::browser_apis::GetOptionalDefinedField(dict, isolate, "endTime",
                                                       &has_end, &end_ms)) {
    return false;
  }
  if (has_end) {
    if (!std::isfinite(end_ms) || end_ms < 0)
      return false;
    out->end_time = base::Time::FromMillisecondsSinceUnixEpoch(end_ms);
  }
  if (out->start_time && out->end_time && *out->start_time > *out->end_time)
    return false;
  int max_results = 100;
  if (dict.Get("maxResults", &max_results) && max_results > 0)
    out->max_results = max_results;
  return true;
}

bool Converter<electron::browser_apis::HistoryAddUrlOptions>::FromV8(
    v8::Isolate* isolate,
    v8::Local<v8::Value> val,
    electron::browser_apis::HistoryAddUrlOptions* out) {
  gin_helper::Dictionary dict;
  if (!ConvertFromV8(isolate, val, &dict))
    return false;
  if (!dict.Get("url", &out->url) || !out->url.is_valid())
    return false;
  dict.Get("title", &out->title);
  bool has_visit_time = false;
  double visit_ms = 0;
  if (!electron::browser_apis::GetOptionalDefinedField(
          dict, isolate, "visitTime", &has_visit_time, &visit_ms)) {
    return false;
  }
  if (has_visit_time) {
    if (!std::isfinite(visit_ms) || visit_ms < 0)
      return false;
    out->visit_time = base::Time::FromMillisecondsSinceUnixEpoch(visit_ms);
  }
  std::string transition;
  if (dict.Get("transition", &transition) && !transition.empty())
    out->transition = std::move(transition);
  return true;
}

v8::Local<v8::Value>
Converter<electron::browser_apis::HistoryVisitRemovedInfo>::ToV8(
    v8::Isolate* isolate,
    const electron::browser_apis::HistoryVisitRemovedInfo& val) {
  auto dict = gin_helper::Dictionary::CreateEmpty(isolate);
  dict.Set("allHistory", val.all_history);
  dict.Set("urls", val.urls);
  return ConvertToV8(isolate, dict);
}

v8::Local<v8::Value>
Converter<electron::browser_apis::FillCredentialResult>::ToV8(
    v8::Isolate* isolate,
    const electron::browser_apis::FillCredentialResult& val) {
  auto dict = gin_helper::Dictionary::CreateEmpty(isolate);
  dict.Set("filled", val.filled);
  if (!val.filled && !val.reason.empty())
    dict.Set("reason", val.reason);
  return ConvertToV8(isolate, dict);
}

}  // namespace gin
