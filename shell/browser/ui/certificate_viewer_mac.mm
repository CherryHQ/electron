// Copyright (c) 2026 Anthropic, PBC.
// Use of this source code is governed by the MIT license that can be
// found in the LICENSE file.

#include "shell/browser/ui/certificate_viewer.h"

#import <Cocoa/Cocoa.h>
#import <SecurityInterface/SFCertificatePanel.h>

#include "net/cert/x509_certificate.h"
#include "net/cert/x509_util_apple.h"

namespace electron {

void ShowPlatformCertificateViewer(net::X509Certificate* cert,
                                   gfx::NativeWindow parent) {
  if (!cert)
    return;

  auto cert_chain =
      net::x509_util::CreateSecCertificateArrayForX509Certificate(cert);
  if (!cert_chain)
    return;

  NSWindow* parent_window = parent ? parent.GetNativeNSWindow() : nil;
  if (parent_window) {
    if (!parent_window.visible || parent_window.attachedSheet)
      return;
    [[[SFCertificatePanel alloc] init]
        beginSheetForWindow:parent_window
              modalDelegate:nil
             didEndSelector:nil
                contextInfo:nil
               certificates:(__bridge NSArray*)cert_chain.get()
                  showGroup:YES];
    return;
  }

  SFCertificatePanel* panel = [[SFCertificatePanel alloc] init];
  [panel runModalForCertificates:(__bridge NSArray*)cert_chain.get()
                       showGroup:YES];
}

}  // namespace electron
