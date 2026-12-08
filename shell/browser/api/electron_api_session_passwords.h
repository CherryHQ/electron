// Copyright (c) 2026 Cherry Studio.
// Use of this source code is governed by the MIT license that can be
// found in the LICENSE file.

#ifndef ELECTRON_SHELL_BROWSER_API_ELECTRON_API_SESSION_PASSWORDS_H_
#define ELECTRON_SHELL_BROWSER_API_ELECTRON_API_SESSION_PASSWORDS_H_

#include <string>

#include "base/memory/weak_ptr.h"
#include "gin/wrappable.h"
#include "shell/browser/event_emitter_mixin.h"
#include "v8/include/v8-local-handle.h"

namespace gin {
class Arguments;
class ObjectTemplateBuilder;
}  // namespace gin

namespace electron {
class ElectronBrowserContext;

namespace api {

class SessionPasswords final
    : public gin::Wrappable<SessionPasswords>,
      public gin_helper::EventEmitterMixin<SessionPasswords> {
 public:
  static SessionPasswords* Create(v8::Isolate* isolate,
                                  ElectronBrowserContext* browser_context);

  explicit SessionPasswords(ElectronBrowserContext* browser_context);
  ~SessionPasswords() override;

  SessionPasswords(const SessionPasswords&) = delete;
  SessionPasswords& operator=(const SessionPasswords&) = delete;

  // gin::Wrappable
  static gin::WrapperInfo kWrapperInfo;
  static const char* GetClassName() { return "SessionPasswords"; }
  gin::ObjectTemplateBuilder GetObjectTemplateBuilder(
      v8::Isolate* isolate) override;
  const gin::WrapperInfo* wrapper_info() const override;
  const char* GetHumanReadableName() const override;

  void Enable();
  v8::Local<v8::Promise> ListSummaries(v8::Isolate* isolate,
                                       gin::Arguments* args);
  v8::Local<v8::Promise> GetSecret(v8::Isolate* isolate, const std::string& id);
  v8::Local<v8::Promise> Save(v8::Isolate* isolate, gin::Arguments* args);
  v8::Local<v8::Promise> Remove(v8::Isolate* isolate, const std::string& id);
  v8::Local<v8::Promise> ImportEntries(v8::Isolate* isolate,
                                       gin::Arguments* args);
  std::string GeneratePassword(gin::Arguments* args);

 private:
  base::WeakPtr<ElectronBrowserContext> browser_context_;
};

}  // namespace api

}  // namespace electron

#endif  // ELECTRON_SHELL_BROWSER_API_ELECTRON_API_SESSION_PASSWORDS_H_
