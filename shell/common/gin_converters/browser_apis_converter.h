// Copyright (c) 2026 Cherry Studio.
// Use of this source code is governed by the MIT license that can be
// found in the LICENSE file.

#ifndef ELECTRON_SHELL_COMMON_GIN_CONVERTERS_BROWSER_APIS_CONVERTER_H_
#define ELECTRON_SHELL_COMMON_GIN_CONVERTERS_BROWSER_APIS_CONVERTER_H_

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "base/files/file_path.h"
#include "base/memory/scoped_refptr.h"
#include "base/time/time.h"
#include "components/download/public/common/download_danger_type.h"
#include "components/download/public/common/download_item.h"
#include "components/security_state/core/security_state.h"
#include "gin/converter.h"
#include "ui/base/page_transition_types.h"
#include "url/gurl.h"

namespace net {
class X509Certificate;
}

namespace electron::browser_apis {

bool IsValidAbsoluteSavePath(const base::FilePath& path);
bool IsValidMaxBytes(double value);

struct SecurityStateInfo {
  SecurityStateInfo();
  SecurityStateInfo(const SecurityStateInfo&);
  SecurityStateInfo& operator=(const SecurityStateInfo&);
  SecurityStateInfo(SecurityStateInfo&&);
  SecurityStateInfo& operator=(SecurityStateInfo&&);
  ~SecurityStateInfo();

  security_state::SecurityLevel level = security_state::NONE;
  bool scheme_is_cryptographic = false;
  std::vector<std::string> cert_status;
  bool displayed_mixed_content = false;
  bool ran_mixed_content = false;
  security_state::MaliciousContentStatus malicious_content_status =
      security_state::MALICIOUS_CONTENT_STATUS_NONE;
  scoped_refptr<net::X509Certificate> certificate;
};

struct NavigationSafetyDetails {
  NavigationSafetyDetails();
  NavigationSafetyDetails(const NavigationSafetyDetails&);
  NavigationSafetyDetails& operator=(const NavigationSafetyDetails&);
  NavigationSafetyDetails(NavigationSafetyDetails&&);
  NavigationSafetyDetails& operator=(NavigationSafetyDetails&&);
  ~NavigationSafetyDetails();

  GURL url;
  std::vector<GURL> redirect_chain;
  int32_t web_contents_id = 0;
  bool is_main_frame = true;
  std::optional<std::string> initiator_origin;
};

struct NavigationSafetyDecision {
  NavigationSafetyDecision();
  NavigationSafetyDecision(const NavigationSafetyDecision&);
  NavigationSafetyDecision& operator=(const NavigationSafetyDecision&);
  NavigationSafetyDecision(NavigationSafetyDecision&&);
  NavigationSafetyDecision& operator=(NavigationSafetyDecision&&);
  ~NavigationSafetyDecision();

  std::string action;
  std::optional<std::string> threat_type;
};

struct DownloadPolicyDetails {
  DownloadPolicyDetails();
  DownloadPolicyDetails(const DownloadPolicyDetails&);
  DownloadPolicyDetails& operator=(const DownloadPolicyDetails&);
  DownloadPolicyDetails(DownloadPolicyDetails&&);
  DownloadPolicyDetails& operator=(DownloadPolicyDetails&&);
  ~DownloadPolicyDetails();

  std::string guid;
  GURL url;
  std::vector<GURL> url_chain;
  std::string suggested_filename;
  std::string mime_type;
  int64_t total_bytes = 0;
  std::optional<int32_t> web_contents_id;
  download::DownloadDangerType danger_type =
      download::DOWNLOAD_DANGER_TYPE_NOT_DANGEROUS;
  download::DownloadItem::InsecureDownloadStatus insecure_status =
      download::DownloadItem::InsecureDownloadStatus::UNKNOWN;
};

struct DownloadPolicyDecision {
  DownloadPolicyDecision();
  DownloadPolicyDecision(const DownloadPolicyDecision&);
  DownloadPolicyDecision& operator=(const DownloadPolicyDecision&);
  DownloadPolicyDecision(DownloadPolicyDecision&&);
  DownloadPolicyDecision& operator=(DownloadPolicyDecision&&);
  ~DownloadPolicyDecision();

  std::string action;
  std::optional<base::FilePath> save_path;
  std::optional<base::FilePath> default_path;
  std::optional<int64_t> max_bytes;
  std::optional<std::string> reason;
};

struct HistoryItemInfo {
  HistoryItemInfo();
  HistoryItemInfo(const HistoryItemInfo&);
  HistoryItemInfo& operator=(const HistoryItemInfo&);
  HistoryItemInfo(HistoryItemInfo&&);
  HistoryItemInfo& operator=(HistoryItemInfo&&);
  ~HistoryItemInfo();

  std::string id;
  GURL url;
  std::u16string title;
  double last_visit_time = 0;
  int visit_count = 0;
  int typed_count = 0;
};

struct HistoryVisitInfo {
  HistoryVisitInfo();
  HistoryVisitInfo(const HistoryVisitInfo&);
  HistoryVisitInfo& operator=(const HistoryVisitInfo&);
  HistoryVisitInfo(HistoryVisitInfo&&);
  HistoryVisitInfo& operator=(HistoryVisitInfo&&);
  ~HistoryVisitInfo();

  std::string visit_id;
  double visit_time = 0;
  std::string transition;
  std::optional<std::string> referring_visit_id;
};

struct HistoryQueryOptions {
  HistoryQueryOptions();
  HistoryQueryOptions(const HistoryQueryOptions&);
  HistoryQueryOptions& operator=(const HistoryQueryOptions&);
  HistoryQueryOptions(HistoryQueryOptions&&);
  HistoryQueryOptions& operator=(HistoryQueryOptions&&);
  ~HistoryQueryOptions();

  std::u16string text;
  std::optional<base::Time> start_time;
  std::optional<base::Time> end_time;
  int max_results = 100;
};

struct HistoryAddUrlOptions {
  HistoryAddUrlOptions();
  HistoryAddUrlOptions(const HistoryAddUrlOptions&);
  HistoryAddUrlOptions& operator=(const HistoryAddUrlOptions&);
  HistoryAddUrlOptions(HistoryAddUrlOptions&&);
  HistoryAddUrlOptions& operator=(HistoryAddUrlOptions&&);
  ~HistoryAddUrlOptions();

  GURL url;
  std::u16string title;
  std::optional<base::Time> visit_time;
  std::string transition = "link";
};

struct HistoryVisitRemovedInfo {
  HistoryVisitRemovedInfo();
  HistoryVisitRemovedInfo(const HistoryVisitRemovedInfo&);
  HistoryVisitRemovedInfo& operator=(const HistoryVisitRemovedInfo&);
  HistoryVisitRemovedInfo(HistoryVisitRemovedInfo&&);
  HistoryVisitRemovedInfo& operator=(HistoryVisitRemovedInfo&&);
  ~HistoryVisitRemovedInfo();

  bool all_history = false;
  std::vector<GURL> urls;
};

struct FillCredentialResult {
  FillCredentialResult();
  FillCredentialResult(bool filled, std::string reason);
  FillCredentialResult(const FillCredentialResult&);
  FillCredentialResult& operator=(const FillCredentialResult&);
  FillCredentialResult(FillCredentialResult&&);
  FillCredentialResult& operator=(FillCredentialResult&&);
  ~FillCredentialResult();

  bool filled = false;
  std::string reason;
};

std::string PageTransitionToString(ui::PageTransition transition);
ui::PageTransition StringToPageTransition(std::string_view transition);

}  // namespace electron::browser_apis

namespace gin {

template <>
struct Converter<security_state::SecurityLevel> {
  static v8::Local<v8::Value> ToV8(v8::Isolate* isolate,
                                   security_state::SecurityLevel val);
};

template <>
struct Converter<security_state::MaliciousContentStatus> {
  static v8::Local<v8::Value> ToV8(v8::Isolate* isolate,
                                   security_state::MaliciousContentStatus val);
};

template <>
struct Converter<download::DownloadDangerType> {
  static v8::Local<v8::Value> ToV8(v8::Isolate* isolate,
                                   download::DownloadDangerType val);
};

template <>
struct Converter<download::DownloadItem::InsecureDownloadStatus> {
  static v8::Local<v8::Value> ToV8(
      v8::Isolate* isolate,
      download::DownloadItem::InsecureDownloadStatus val);
};

template <>
struct Converter<download::DownloadItem::TargetDisposition> {
  static v8::Local<v8::Value> ToV8(
      v8::Isolate* isolate,
      download::DownloadItem::TargetDisposition val);
};

template <>
struct Converter<electron::browser_apis::SecurityStateInfo> {
  static v8::Local<v8::Value> ToV8(
      v8::Isolate* isolate,
      const electron::browser_apis::SecurityStateInfo& val);
};

template <>
struct Converter<electron::browser_apis::NavigationSafetyDetails> {
  static v8::Local<v8::Value> ToV8(
      v8::Isolate* isolate,
      const electron::browser_apis::NavigationSafetyDetails& val);
};

template <>
struct Converter<electron::browser_apis::NavigationSafetyDecision> {
  static bool FromV8(v8::Isolate* isolate,
                     v8::Local<v8::Value> val,
                     electron::browser_apis::NavigationSafetyDecision* out);
};

template <>
struct Converter<electron::browser_apis::DownloadPolicyDetails> {
  static v8::Local<v8::Value> ToV8(
      v8::Isolate* isolate,
      const electron::browser_apis::DownloadPolicyDetails& val);
};

template <>
struct Converter<electron::browser_apis::DownloadPolicyDecision> {
  static bool FromV8(v8::Isolate* isolate,
                     v8::Local<v8::Value> val,
                     electron::browser_apis::DownloadPolicyDecision* out);
};

template <>
struct Converter<electron::browser_apis::HistoryItemInfo> {
  static v8::Local<v8::Value> ToV8(
      v8::Isolate* isolate,
      const electron::browser_apis::HistoryItemInfo& val);
};

template <>
struct Converter<electron::browser_apis::HistoryVisitInfo> {
  static v8::Local<v8::Value> ToV8(
      v8::Isolate* isolate,
      const electron::browser_apis::HistoryVisitInfo& val);
};

template <>
struct Converter<electron::browser_apis::HistoryQueryOptions> {
  static bool FromV8(v8::Isolate* isolate,
                     v8::Local<v8::Value> val,
                     electron::browser_apis::HistoryQueryOptions* out);
};

template <>
struct Converter<electron::browser_apis::HistoryAddUrlOptions> {
  static bool FromV8(v8::Isolate* isolate,
                     v8::Local<v8::Value> val,
                     electron::browser_apis::HistoryAddUrlOptions* out);
};

template <>
struct Converter<electron::browser_apis::HistoryVisitRemovedInfo> {
  static v8::Local<v8::Value> ToV8(
      v8::Isolate* isolate,
      const electron::browser_apis::HistoryVisitRemovedInfo& val);
};

template <>
struct Converter<electron::browser_apis::FillCredentialResult> {
  static v8::Local<v8::Value> ToV8(
      v8::Isolate* isolate,
      const electron::browser_apis::FillCredentialResult& val);
};

}  // namespace gin

#endif  // ELECTRON_SHELL_COMMON_GIN_CONVERTERS_BROWSER_APIS_CONVERTER_H_
