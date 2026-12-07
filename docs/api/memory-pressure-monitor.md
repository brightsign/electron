# memoryPressureMonitor

> Monitor and trigger system memory pressure events.

Process: [Main](../glossary.md#main-process)

## Events

The `memoryPressureMonitor` module emits the following events:

### Event: 'memory-pressure'

Returns:

* `level` string - The memory pressure level. Can be `moderate` or `critical`.

Emitted when the main process is notified of memory pressure, either by the
operating system or by `notifyMemoryPressure()`. The return to no memory
pressure is not reported.

At the `moderate` level, modules should free buffers that are cheap to
re-allocate and not immediately needed.

At the `critical` level, modules should free all possible memory. The
alternative is to be killed by the system, which means all memory will have to
be re-created, plus the cost of a cold start.

Apps may react by closing non-essential windows or tabs, clearing caches,
dropping undo history, or other memory-saving measures.

## Methods

The `memoryPressureMonitor` module has the following methods:

### `memoryPressureMonitor.getCurrentPressureLevel()`

Returns `string` - The memory pressure level last set with
`notifyMemoryPressure()`. Can be `none`, `moderate`, or `critical`. It is
`none` until `notifyMemoryPressure()` is called.

### `memoryPressureMonitor.notifyMemoryPressure(level)`

* `level` string - The memory pressure level. Must be `none`, `moderate`, or
  `critical`.

Notifies the main process and all renderer processes of memory pressure at
`level`. This causes Chromium internals (the Blink resource cache, the V8
garbage collector, the network cache, the decoded image cache, etc.) to
release memory as if the operating system had reported memory pressure.

The notification is a one-off: the processes are then told that the memory
pressure is over, so they don't keep limiting their memory use. Call
`notifyMemoryPressure()` again to release memory again.

`none` only sets the level that `getCurrentPressureLevel()` returns; nothing is
notified.

Use this when your application knows that external resources held by the
Electron process are causing system-wide memory pressure, and you want Electron
to proactively release caches and run garbage collection across all processes.

While memory pressure notifications are suppressed (e.g. during memory
measurement), the notification is dropped in the processes that suppress them.

```js
const { memoryPressureMonitor } = require('electron')

// Listen for memory pressure notifications
memoryPressureMonitor.on('memory-pressure', (level) => {
  console.log(`Memory pressure: ${level}`)
  if (level === 'critical') {
    // Close non-essential windows, drop caches, etc.
  }
})

// Trigger memory pressure to force Electron to release caches
memoryPressureMonitor.notifyMemoryPressure('critical')

// Query the level last set with notifyMemoryPressure()
console.log(memoryPressureMonitor.getCurrentPressureLevel())
```
