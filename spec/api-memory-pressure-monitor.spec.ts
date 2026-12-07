import { BrowserWindow, memoryPressureMonitor } from 'electron/main';

import { afterEach, describe, expect, it } from 'vitest';

import { setTimeout } from 'node:timers/promises';

import { waitUntil } from './lib/spec-helpers.ts';
import { closeAllWindows } from './lib/window-helpers.ts';

describe('memoryPressureMonitor', () => {
  afterEach(() => {
    memoryPressureMonitor.removeAllListeners('memory-pressure');
    memoryPressureMonitor.notifyMemoryPressure('none');
  });

  it('is an EventEmitter', () => {
    expect(memoryPressureMonitor.on).toBeTypeOf('function');
    expect(memoryPressureMonitor.removeListener).toBeTypeOf('function');
    expect(memoryPressureMonitor.emit).toBeTypeOf('function');
  });

  describe('memoryPressureMonitor.getCurrentPressureLevel()', () => {
    it('returns the level set with notifyMemoryPressure()', () => {
      memoryPressureMonitor.notifyMemoryPressure('critical');
      expect(memoryPressureMonitor.getCurrentPressureLevel()).toBe('critical');

      memoryPressureMonitor.notifyMemoryPressure('moderate');
      expect(memoryPressureMonitor.getCurrentPressureLevel()).toBe('moderate');

      memoryPressureMonitor.notifyMemoryPressure('none');
      expect(memoryPressureMonitor.getCurrentPressureLevel()).toBe('none');
    });
  });

  describe('memoryPressureMonitor.notifyMemoryPressure(level)', () => {
    it('emits memory-pressure with the level', () => {
      const levels: string[] = [];
      memoryPressureMonitor.on('memory-pressure', (level) => levels.push(level));
      memoryPressureMonitor.notifyMemoryPressure('critical');
      memoryPressureMonitor.notifyMemoryPressure('moderate');
      // The return to no pressure after each notification is not emitted.
      expect(levels).toEqual(['critical', 'moderate']);
    });

    it('does not emit memory-pressure for "none"', async () => {
      const levels: string[] = [];
      memoryPressureMonitor.on('memory-pressure', (level) => levels.push(level));
      memoryPressureMonitor.notifyMemoryPressure('none');
      await setTimeout(100);
      expect(levels).toEqual([]);
    });

    it('rejects invalid levels', () => {
      expect(() => memoryPressureMonitor.notifyMemoryPressure('invalid' as any)).toThrow(
        /Invalid memory pressure level/
      );
      expect(() => memoryPressureMonitor.notifyMemoryPressure('' as any)).toThrow(/Invalid memory pressure level/);
      expect(() => memoryPressureMonitor.notifyMemoryPressure(42 as any)).toThrow();
    });
  });

  describe('cross-process notification', () => {
    afterEach(closeAllWindows);

    const createWindow = async () => {
      const w = new BrowserWindow({
        show: false,
        webPreferences: { nodeIntegration: true, contextIsolation: false }
      });
      await w.loadURL('data:text/html,<h1>test</h1>');
      return w;
    };

    const heapUsed = (w: BrowserWindow): Promise<number> =>
      w.webContents.executeJavaScript('process.memoryUsage().heapUsed');

    // Allocates about 80 MB of objects and then drops them, so that they can
    // be garbage collected but are not yet. Returns the heap size then.
    const allocateGarbage = async (w: BrowserWindow) => {
      await w.webContents.executeJavaScript(`
        globalThis._garbage = [];
        for (let i = 0; i < 200000; i++) {
          globalThis._garbage.push({ data: new Array(100).fill('x'.repeat(4)) });
        }
        globalThis._garbage = null;
      `);
      // The allocation starts a V8 marking cycle, which keeps the objects it
      // sees allocated. A memory pressure GC would only finish that cycle and
      // free nothing, so let the cycle finish first.
      await setTimeout(1000);
      return heapUsed(w);
    };

    const waitForHeapBelow = (w: BrowserWindow, limit: number) =>
      waitUntil(async () => (await heapUsed(w)) < limit, { rate: 100, timeout: 5000 });

    it('does not collect the garbage without a notification', async () => {
      const w = await createWindow();
      const heapBefore = await allocateGarbage(w);
      await setTimeout(500);
      // V8 may collect some of it in the background, but not most of it.
      expect(await heapUsed(w)).toBeGreaterThan(heapBefore * 0.5);
    });

    it('collects garbage in the renderer on critical pressure', async () => {
      const w = await createWindow();
      const heapBefore = await allocateGarbage(w);
      memoryPressureMonitor.notifyMemoryPressure('critical');
      await waitForHeapBelow(w, heapBefore * 0.5);
    });

    it('collects garbage in the renderer on moderate pressure', async () => {
      const w = await createWindow();
      const heapBefore = await allocateGarbage(w);
      memoryPressureMonitor.notifyMemoryPressure('moderate');
      await waitForHeapBelow(w, heapBefore * 0.5);
    });

    it('collects garbage in every renderer process', async () => {
      const [w1, w2] = await Promise.all([createWindow(), createWindow()]);
      const [heapBefore1, heapBefore2] = await Promise.all([allocateGarbage(w1), allocateGarbage(w2)]);
      memoryPressureMonitor.notifyMemoryPressure('critical');
      await Promise.all([waitForHeapBelow(w1, heapBefore1 * 0.5), waitForHeapBelow(w2, heapBefore2 * 0.5)]);
    });

    it('collects garbage again on each notification', async () => {
      const w = await createWindow();
      for (let i = 0; i < 2; i++) {
        const heapBefore = await allocateGarbage(w);
        memoryPressureMonitor.notifyMemoryPressure('critical');
        await waitForHeapBelow(w, heapBefore * 0.5);
      }
      expect(await w.webContents.executeJavaScript('document.querySelector("h1").textContent')).toBe('test');
    });
  });
});
