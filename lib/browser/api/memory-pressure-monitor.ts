import { EventEmitter } from 'events';

const { createMemoryPressureMonitor, getCurrentPressureLevel, notifyMemoryPressure } = process._linkedBinding(
  'electron_browser_memory_pressure_monitor'
);

// Hold the native MemoryPressureMonitor at module level so it is never
// garbage-collected while this module is alive; it emits this module's events.
let monitor: NodeJS.EventEmitter | undefined;

class MemoryPressureMonitor extends EventEmitter implements Electron.MemoryPressureMonitor {
  constructor() {
    super();
    // Don't register for memory pressure notifications until there's a
    // listener.
    this.once('newListener', () => {
      monitor = createMemoryPressureMonitor();
      monitor.emit = this.emit.bind(this);
    });
  }

  getCurrentPressureLevel() {
    return getCurrentPressureLevel();
  }

  notifyMemoryPressure(level: 'none' | 'moderate' | 'critical') {
    notifyMemoryPressure(level);
  }
}

module.exports = new MemoryPressureMonitor();
