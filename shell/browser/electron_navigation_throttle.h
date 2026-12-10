// Copyright (c) 2018 GitHub, Inc.
// Use of this source code is governed by the MIT license that can be
// found in the LICENSE file.

#ifndef ELECTRON_SHELL_BROWSER_ELECTRON_NAVIGATION_THROTTLE_H_
#define ELECTRON_SHELL_BROWSER_ELECTRON_NAVIGATION_THROTTLE_H_

#include <optional>

#include "base/memory/weak_ptr.h"
#include "content/public/browser/navigation_throttle.h"
#include "shell/common/gin_converters/browser_apis_converter.h"

namespace electron {

class ElectronNavigationThrottle : public content::NavigationThrottle {
 public:
  explicit ElectronNavigationThrottle(
      content::NavigationThrottleRegistry& registry);
  ~ElectronNavigationThrottle() override;

  // disable copy
  ElectronNavigationThrottle(const ElectronNavigationThrottle&) = delete;
  ElectronNavigationThrottle& operator=(const ElectronNavigationThrottle&) =
      delete;

  // content::NavigationThrottle
  ElectronNavigationThrottle::ThrottleCheckResult WillStartRequest() override;
  ElectronNavigationThrottle::ThrottleCheckResult WillRedirectRequest()
      override;

  const char* GetNameForLogging() override;

 private:
  ThrottleCheckResult MaybeCheckNavigationSafety();
  void OnNavigationSafetyDecision(
      std::optional<browser_apis::NavigationSafetyDecision> decision);
  void FinishDeferredSafetyNavigation(ThrottleCheckResult result);

  bool in_safety_check_ = false;
  std::optional<ThrottleCheckResult> sync_safety_result_;
  base::WeakPtrFactory<ElectronNavigationThrottle> weak_factory_{this};
};

}  // namespace electron

#endif  // ELECTRON_SHELL_BROWSER_ELECTRON_NAVIGATION_THROTTLE_H_
