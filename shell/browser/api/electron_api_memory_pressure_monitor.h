// Copyright (c) 2025 GitHub, Inc.
// Use of this source code is governed by the MIT license that can be
// found in the LICENSE file.

#ifndef ELECTRON_SHELL_BROWSER_API_ELECTRON_API_MEMORY_PRESSURE_MONITOR_H_
#define ELECTRON_SHELL_BROWSER_API_ELECTRON_API_MEMORY_PRESSURE_MONITOR_H_

#include <memory>

#include "base/memory/memory_pressure_level.h"
#include "gin/wrappable.h"
#include "shell/browser/event_emitter_mixin.h"
#include "shell/browser/native_peer.h"

namespace gin {
class ObjectTemplateBuilder;
}  // namespace gin

namespace electron::api {

// Emits 'memory-pressure' when the browser process is notified of memory
// pressure, by the OS or by notifyMemoryPressure().
class MemoryPressureMonitor final
    : public gin::Wrappable<MemoryPressureMonitor>,
      public gin_helper::EventEmitterMixin<MemoryPressureMonitor> {
 public:
  static MemoryPressureMonitor* Create(v8::Isolate* isolate);

  // gin::Wrappable
  static const gin::WrapperInfo kWrapperInfo;
  const gin::WrapperInfo* wrapper_info() const override;
  const char* GetHumanReadableName() const override;
  gin::ObjectTemplateBuilder GetObjectTemplateBuilder(
      v8::Isolate* isolate) override;
  const char* GetClassName() const { return "MemoryPressureMonitor"; }

  // Make public for cppgc::MakeGarbageCollected.
  MemoryPressureMonitor();
  ~MemoryPressureMonitor() override;

  // disable copy
  MemoryPressureMonitor(const MemoryPressureMonitor&) = delete;
  MemoryPressureMonitor& operator=(const MemoryPressureMonitor&) = delete;

 private:
  class Listener;

  void OnMemoryPressure(base::MemoryPressureLevel level);

  std::unique_ptr<Listener, NativePeerBase::Deleter> listener_;
};

}  // namespace electron::api

#endif  // ELECTRON_SHELL_BROWSER_API_ELECTRON_API_MEMORY_PRESSURE_MONITOR_H_
