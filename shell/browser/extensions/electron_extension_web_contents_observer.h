// Copyright 2014 The Chromium Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef ELECTRON_SHELL_BROWSER_EXTENSIONS_ELECTRON_EXTENSION_WEB_CONTENTS_OBSERVER_H_
#define ELECTRON_SHELL_BROWSER_EXTENSIONS_ELECTRON_EXTENSION_WEB_CONTENTS_OBSERVER_H_

#include "base/containers/flat_set.h"
#include "content/public/browser/global_routing_id.h"
#include "content/public/browser/web_contents_user_data.h"
#include "extensions/browser/extension_web_contents_observer.h"

namespace extensions {

// The app_shell version of ExtensionWebContentsObserver.
class ElectronExtensionWebContentsObserver
    : public ExtensionWebContentsObserver,
      public content::WebContentsUserData<
          ElectronExtensionWebContentsObserver> {
 public:
  ~ElectronExtensionWebContentsObserver() override;

  // disable copy
  ElectronExtensionWebContentsObserver(
      const ElectronExtensionWebContentsObserver&) = delete;
  ElectronExtensionWebContentsObserver& operator=(
      const ElectronExtensionWebContentsObserver&) = delete;

  // Creates and initializes an instance of this class for the given
  // |web_contents|, if it doesn't already exist.
  static void CreateForWebContents(content::WebContents* web_contents);

  void SyncTabIdToAllFrames();

 private:
  friend class content::WebContentsUserData<
      ElectronExtensionWebContentsObserver>;

  explicit ElectronExtensionWebContentsObserver(
      content::WebContents* web_contents);

  // ExtensionWebContentsObserver:
  void InitializeRenderFrame(
      content::RenderFrameHost* render_frame_host) override;
  void RenderFrameCreated(content::RenderFrameHost* render_frame_host) override;
  void RenderFrameDeleted(content::RenderFrameHost* render_frame_host) override;

  void SendTabIdToFrame(content::RenderFrameHost* render_frame_host);

  base::flat_set<content::GlobalRenderFrameHostId> tab_id_sent_frames_;

  WEB_CONTENTS_USER_DATA_KEY_DECL();
};

}  // namespace extensions

#endif  // ELECTRON_SHELL_BROWSER_EXTENSIONS_ELECTRON_EXTENSION_WEB_CONTENTS_OBSERVER_H_
