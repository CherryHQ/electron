// Copyright (c) 2026 Cherry Studio.
// Use of this source code is governed by the MIT license that can be
// found in the LICENSE file.

#ifndef ELECTRON_SHELL_BROWSER_HISTORY_ELECTRON_HISTORY_TAB_HELPER_H_
#define ELECTRON_SHELL_BROWSER_HISTORY_ELECTRON_HISTORY_TAB_HELPER_H_

#include "content/public/browser/web_contents_observer.h"
#include "content/public/browser/web_contents_user_data.h"

namespace content {
class NavigationEntry;
class NavigationHandle;
class WebContents;
}  // namespace content

namespace electron::history_api {

class ElectronHistoryTabHelper final
    : public content::WebContentsUserData<ElectronHistoryTabHelper>,
      public content::WebContentsObserver {
 public:
  ~ElectronHistoryTabHelper() override;

  ElectronHistoryTabHelper(const ElectronHistoryTabHelper&) = delete;
  ElectronHistoryTabHelper& operator=(const ElectronHistoryTabHelper&) = delete;

 private:
  friend class content::WebContentsUserData<ElectronHistoryTabHelper>;
  explicit ElectronHistoryTabHelper(content::WebContents* web_contents);

  // content::WebContentsObserver:
  void DidFinishNavigation(
      content::NavigationHandle* navigation_handle) override;
  void TitleWasSet(content::NavigationEntry* entry) override;
  void WebContentsDestroyed() override;

  int num_title_changes_ = 0;

  WEB_CONTENTS_USER_DATA_KEY_DECL();
};

}  // namespace electron::history_api

#endif  // ELECTRON_SHELL_BROWSER_HISTORY_ELECTRON_HISTORY_TAB_HELPER_H_
