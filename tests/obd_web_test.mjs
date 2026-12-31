import test from 'node:test';
import assert from 'node:assert/strict';
import { InputState } from '../firmware/obd-1.75b/main/web/input.mjs';

test('multitouch, cancel, disconnect and restore release held inputs', () => {
  const input = new InputState();
  input.press(1, 1); assert.equal(input.buttons, 0);
  input.setConnected(true);
  input.press(1, 1); input.press(2, 2); assert.equal(input.buttons, 3);
  input.release(1); assert.equal(input.buttons, 2);
  input.release(2); assert.equal(input.buttons, 0);
  input.press(1, 1); input.press(3, 1);
  input.release(1); assert.equal(input.buttons, 1);
  input.setConnected(false); assert.equal(input.buttons, 0);
  input.setConnected(true); assert.equal(input.buttons, 0);
  input.press(4, 1); input.restoreReal();
  assert.equal(input.buttons, 0); assert.equal(input.restore, true);
});

test('missing snapshots and one failed heartbeat preserve the control session', async t => {
  const elements = new Map();
  const previousDocument = globalThis.document;
  const previousWindow = globalThis.window;
  globalThis.document = {
    hidden: false,
    body: { classList: { toggle() {}, remove() {} } },
    addEventListener() {},
    getElementById(id) {
      if (!elements.has(id)) {
        elements.set(id, {
          listeners: new Map(),
          addEventListener(event, listener) { this.listeners.set(event, listener); },
          setPointerCapture() {},
          classList: { toggle() {} }
        });
      }
      return elements.get(id);
    }
  };
  globalThis.window = { addEventListener() {} };
  t.after(() => {
    globalThis.document = previousDocument;
    globalThis.window = previousWindow;
  });

  const requests = [];
  t.mock.method(globalThis, 'fetch', async (path, options) => {
    requests.push([path, options.body]);
    if (path === '/api/session') return { ok: true, json: async () => ({ session: 42 }) };
    if (path === '/api/control') {
      if (requests.length === 4) throw new TypeError('Network error');
      const snapshot = requests.length === 2 ? {} : { rpm: 800, speed: 10, target: 4000 };
      return { ok: true, json: async () => snapshot };
    }
    return { ok: false, status: 503 };
  });

  let nextLoop;
  let scheduled = new Promise(resolve => { nextLoop = resolve; });
  t.mock.method(globalThis, 'setTimeout', (callback, delay) => {
    if (delay !== 550) nextLoop(callback);
  });
  await import('../firmware/obd-1.75b/main/web/app.mjs');
  let next = await scheduled;
  assert.equal(elements.get('connection').textContent, '已连接');
  assert.equal(elements.get('throttle').disabled, false);

  async function runNext() {
    scheduled = new Promise(resolve => { nextLoop = resolve; });
    await next();
    next = await scheduled;
  }
  await runNext();
  assert.equal(elements.get('rpm').textContent, 800);
  const throttle = elements.get('throttle');
  throttle.listeners.get('pointerdown')({ pointerId: 1, preventDefault() {} });
  await runNext();
  assert.equal(throttle.disabled, true);
  assert.equal(elements.get('connection').textContent, '正在恢复连接…');
  assert.equal(elements.get('rpm').textContent, 800);
  await runNext();
  assert.equal(throttle.disabled, false);
  assert.equal(elements.get('connection').textContent, '已连接');
  assert.deepEqual(requests, [
    ['/api/session', undefined], ['/api/control', '42 1 0 0'], ['/api/control', '42 2 0 0'],
    ['/api/control', '42 3 1 0'], ['/api/control', '42 4 0 0']
  ]);
});
