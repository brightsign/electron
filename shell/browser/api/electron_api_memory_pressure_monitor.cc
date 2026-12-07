// Copyright (c) 2025 GitHub, Inc.
// Use of this source code is governed by the MIT license that can be
// found in the LICENSE file.

#include "shell/browser/api/electron_api_memory_pressure_monitor.h"

#include <optional>
#include <string>
#include <string_view>
#include <utility>

#include "base/memory/memory_pressure_listener.h"
#include "content/browser/renderer_host/render_process_host_impl.h"  // nogncheck
#include "content/public/browser/render_process_host.h"
#include "gin/object_template_builder.h"
#include "shell/browser/javascript_environment.h"
#include "shell/common/gin_helper/dictionary.h"
#include "shell/common/gin_helper/wrappable_pointer_tags.h"
#include "shell/common/node_includes.h"
#include "v8/include/cppgc/allocation.h"
#include "v8/include/v8-cppgc.h"

namespace gin {

template <>
struct Converter<base::MemoryPressureLevel> {
  static v8::Local<v8::Value> ToV8(v8::Isolate* isolate,
                                   base::MemoryPressureLevel in) {
    switch (in) {
      case base::MEMORY_PRESSURE_LEVEL_NONE:
        return StringToV8(isolate, "none");
      case base::MEMORY_PRESSURE_LEVEL_MODERATE:
        return StringToV8(isolate, "moderate");
      case base::MEMORY_PRESSURE_LEVEL_CRITICAL:
        return StringToV8(isolate, "critical");
    }
  }
};

}  // namespace gin

namespace electron::api {

namespace {

// The level last passed to notifyMemoryPressure(). Only used on the UI thread.
base::MemoryPressureLevel g_last_notified_level =
    base::MEMORY_PRESSURE_LEVEL_NONE;

std::optional<base::MemoryPressureLevel> ParseMemoryPressureLevel(
    std::string_view level) {
  if (level == "none")
    return base::MEMORY_PRESSURE_LEVEL_NONE;
  if (level == "moderate")
    return base::MEMORY_PRESSURE_LEVEL_MODERATE;
  if (level == "critical")
    return base::MEMORY_PRESSURE_LEVEL_CRITICAL;
  return std::nullopt;
}

// Sets the memory pressure level of the browser process and of every renderer
// process.
void SetMemoryPressureLevel(base::MemoryPressureLevel level) {
  base::MemoryPressureListener::NotifyMemoryPressure(level);

  // A renderer running in the browser process shares its level.
  if (content::RenderProcessHost::run_renderer_in_process())
    return;
  for (auto it = content::RenderProcessHost::AllHostsIterator(); !it.IsAtEnd();
       it.Advance()) {
    content::RenderProcessHost* host = it.GetCurrentValue();
    if (!host->IsInitializedAndNotDead())
      continue;
    static_cast<content::RenderProcessHostImpl*>(host)
        ->NotifyMemoryPressureToRenderer(level);
  }
}

base::MemoryPressureLevel GetCurrentPressureLevel() {
  return g_last_notified_level;
}

void NotifyMemoryPressure(v8::Isolate* isolate, const std::string& level_name) {
  std::optional<base::MemoryPressureLevel> level =
      ParseMemoryPressureLevel(level_name);
  if (!level) {
    isolate->ThrowException(v8::Exception::TypeError(
        gin::StringToV8(isolate,
                        "Invalid memory pressure level, must be "
                        "'none', 'moderate', or 'critical'")));
    return;
  }

  g_last_notified_level = *level;
  if (*level == base::MEMORY_PRESSURE_LEVEL_NONE)
    return;

  // The memory pressure level is a state that lasts until it is set again,
  // and on Linux no platform monitor sets it. Notify `level` and then return
  // to no pressure, so that the notification asks for memory to be released
  // without capping memory use from then on.
  SetMemoryPressureLevel(*level);
  SetMemoryPressureLevel(base::MEMORY_PRESSURE_LEVEL_NONE);
}

}  // namespace

// Registers for memory pressure notifications on behalf of the wrapper.
class MemoryPressureMonitor::Listener final
    : public NativePeer<MemoryPressureMonitor>,
      private base::MemoryPressureListener {
 public:
  explicit Listener(MemoryPressureMonitor* monitor)
      : NativePeer<MemoryPressureMonitor>(monitor),
        registration_(
            std::in_place,
            base::MemoryPressureListenerTag::kElectronMemoryPressureMonitor,
            static_cast<base::MemoryPressureListener*>(this)) {
    StartObservingShutdown();
  }

 private:
  ~Listener() override = default;

  // base::MemoryPressureListener:
  void OnMemoryPressure(base::MemoryPressureLevel level) override {
    // The level going back to none is not reported.
    if (level == base::MEMORY_PRESSURE_LEVEL_NONE)
      return;
    if (auto monitor = wrapper())
      monitor->OnMemoryPressure(level);
  }

  // NativePeer:
  void TearDownNative() override { registration_.reset(); }

  std::optional<base::MemoryPressureListenerRegistration> registration_;
};

const gin::WrapperInfo MemoryPressureMonitor::kWrapperInfo =
    electron::MakeWrapperInfo(electron::kElectronMemoryPressureMonitor);

MemoryPressureMonitor::MemoryPressureMonitor()
    : listener_(NativePeer<MemoryPressureMonitor>::Create<Listener>(this)) {}

MemoryPressureMonitor::~MemoryPressureMonitor() = default;

void MemoryPressureMonitor::OnMemoryPressure(base::MemoryPressureLevel level) {
  EmitWithoutEvent("memory-pressure", level);
}

// static
MemoryPressureMonitor* MemoryPressureMonitor::Create(v8::Isolate* isolate) {
  return cppgc::MakeGarbageCollected<MemoryPressureMonitor>(
      isolate->GetCppHeap()->GetAllocationHandle());
}

gin::ObjectTemplateBuilder MemoryPressureMonitor::GetObjectTemplateBuilder(
    v8::Isolate* isolate) {
  return gin_helper::EventEmitterMixin<
      MemoryPressureMonitor>::GetObjectTemplateBuilder(isolate);
}

const gin::WrapperInfo* MemoryPressureMonitor::wrapper_info() const {
  return &kWrapperInfo;
}

const char* MemoryPressureMonitor::GetHumanReadableName() const {
  return "Electron / MemoryPressureMonitor";
}

}  // namespace electron::api

namespace {

using electron::api::MemoryPressureMonitor;

void Initialize(v8::Local<v8::Object> exports,
                v8::Local<v8::Value> unused,
                v8::Local<v8::Context> context,
                void* priv) {
  v8::Isolate* const isolate = electron::JavascriptEnvironment::GetIsolate();
  gin_helper::Dictionary dict{isolate, exports};
  dict.SetMethod<&MemoryPressureMonitor::Create>("createMemoryPressureMonitor");
  dict.SetMethod<&electron::api::GetCurrentPressureLevel>(
      "getCurrentPressureLevel");
  dict.SetMethod<&electron::api::NotifyMemoryPressure>("notifyMemoryPressure");
}

}  // namespace

NODE_LINKED_BINDING_CONTEXT_AWARE(electron_browser_memory_pressure_monitor,
                                  Initialize)
