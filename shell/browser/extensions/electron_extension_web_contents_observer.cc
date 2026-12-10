// Copyright 2014 The Chromium Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "shell/browser/extensions/electron_extension_web_contents_observer.h"

#include "content/public/browser/render_frame_host.h"
#include "content/public/browser/web_contents.h"
#include "content/public/browser/web_contents_user_data.h"
#include "extensions/common/mojom/frame.mojom.h"
#include "shell/browser/api/electron_api_web_contents.h"

namespace extensions {

ElectronExtensionWebContentsObserver::ElectronExtensionWebContentsObserver(
    content::WebContents* web_contents)
    : ExtensionWebContentsObserver(web_contents),
      content::WebContentsUserData<ElectronExtensionWebContentsObserver>(
          *web_contents) {}

ElectronExtensionWebContentsObserver::~ElectronExtensionWebContentsObserver() =
    default;

void ElectronExtensionWebContentsObserver::CreateForWebContents(
    content::WebContents* web_contents) {
  content::WebContentsUserData<
      ElectronExtensionWebContentsObserver>::CreateForWebContents(web_contents);

  // Initialize this instance if necessary.
  FromWebContents(web_contents)->Initialize();
}

void ElectronExtensionWebContentsObserver::InitializeRenderFrame(
    content::RenderFrameHost* render_frame_host) {
  ExtensionWebContentsObserver::InitializeRenderFrame(render_frame_host);
  SendTabIdToFrame(render_frame_host);
}

void ElectronExtensionWebContentsObserver::RenderFrameCreated(
    content::RenderFrameHost* render_frame_host) {
  ExtensionWebContentsObserver::RenderFrameCreated(render_frame_host);
  SendTabIdToFrame(render_frame_host);
}

void ElectronExtensionWebContentsObserver::RenderFrameDeleted(
    content::RenderFrameHost* render_frame_host) {
  if (render_frame_host)
    tab_id_sent_frames_.erase(render_frame_host->GetGlobalId());
  ExtensionWebContentsObserver::RenderFrameDeleted(render_frame_host);
}

void ElectronExtensionWebContentsObserver::SyncTabIdToAllFrames() {
  if (!initialized() || !web_contents())
    return;
  web_contents()->ForEachRenderFrameHost(
      [this](content::RenderFrameHost* render_frame_host) {
        SendTabIdToFrame(render_frame_host);
      });
}

void ElectronExtensionWebContentsObserver::SendTabIdToFrame(
    content::RenderFrameHost* render_frame_host) {
  if (!initialized() || !render_frame_host ||
      !render_frame_host->IsRenderFrameLive() || !web_contents()) {
    return;
  }
  const content::GlobalRenderFrameHostId global_id =
      render_frame_host->GetGlobalId();
  if (tab_id_sent_frames_.contains(global_id))
    return;
  auto* api_wc = electron::api::WebContents::From(web_contents());
  if (!api_wc || api_wc->ID() < 0)
    return;
  if (auto* local_frame = GetLocalFrame(render_frame_host)) {
    tab_id_sent_frames_.insert(global_id);
    local_frame->SetTabId(api_wc->ID());
  }
}

WEB_CONTENTS_USER_DATA_KEY_IMPL(ElectronExtensionWebContentsObserver);

}  // namespace extensions
