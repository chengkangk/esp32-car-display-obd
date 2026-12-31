import { InputState } from './input.mjs';

const input = new InputState();
const $ = id => document.getElementById(id);
const pedals = [[$('throttle'), 1], [$('brake'), 2]];
let session = 0;
let sequence = 0;
let generation = 0;
let lastControlAt;
const diagnostics = new URLSearchParams(globalThis.location?.search).get('debug') === '1'
  ? $('diagnostics') : null;
const recentIssues = [];
if (diagnostics) diagnostics.hidden = false;

function recordIssue(reason) {
  const gap = lastControlAt === undefined ? '' :
    ` · 上次控制响应距今 ${Math.round(performance.now() - lastControlAt)}ms`;
  const entry = `${new Date().toLocaleTimeString()} ${reason}${gap}`;
  console.warn('Simulator:', entry);
  if (diagnostics) {
    recentIssues.push(entry);
    if (recentIssues.length > 5) recentIssues.shift();
    diagnostics.textContent = recentIssues.join('\n');
  }
}

function paintInput() {
  for (const [element, bit] of pedals) {
    element.disabled = !input.connected;
    element.classList.toggle('held', Boolean(input.buttons & bit));
  }
  $('restore').disabled = !input.connected;
}
function disconnect(message = '已断开，正在重新连接…') {
  generation++;
  input.setConnected(false);
  session = 0;
  $('connection').textContent = '已断开';
  $('hint').textContent = message;
  $('rpm').textContent = $('speed').textContent = '--';
  $('progress').value = 0;
  document.body.classList.remove('perfect');
  paintInput();
}
for (const [element, bit] of pedals) {
  element.addEventListener('pointerdown', event => {
    event.preventDefault();
    if (!input.connected) return;
    element.setPointerCapture(event.pointerId);
    input.press(event.pointerId, bit);
    paintInput();
  });
  for (const name of ['pointerup', 'pointercancel', 'lostpointercapture']) {
    element.addEventListener(name, event => { input.release(event.pointerId); paintInput(); });
  }
  element.addEventListener('contextmenu', event => event.preventDefault());
}
$('restore').addEventListener('click', () => { input.restoreReal(); paintInput(); });

// A single serialized loop prevents heartbeat/release/restore reordering.
// Every response has a deadline; disconnect always clears the held pointers.
async function call(path, options = {}) {
  const controller = new AbortController();
  const timer = setTimeout(() => controller.abort(), 550);
  try {
    const response = await fetch(path, { cache: 'no-store', ...options, signal: controller.signal });
    if (!response.ok) {
      const error = new Error(`${path}: HTTP ${response.status}`);
      error.status = response.status;
      throw error;
    }
    return await response.json();
  } finally { clearTimeout(timer); }
}
function releaseOnLeave(event) {
  input.clear();
  paintInput();
  if (session) {
    recordIssue(event.type);
    // Best effort. The firmware lease is the authoritative release fallback.
    navigator.sendBeacon('/api/control', `${session} ${++sequence} 0 0`);
  }
  disconnect('已断开，返回页面后重新连接。');
}
document.addEventListener('visibilitychange', event => { if (document.hidden) releaseOnLeave(event); });
window.addEventListener('pagehide', releaseOnLeave);
window.addEventListener('blur', releaseOnLeave);

async function step() {
  if (document.hidden) return;
  const version = generation;
  try {
    if (!session) {
      const opened = await call('/api/session', { method: 'POST' });
      if (version !== generation) return;
      session = opened.session;
      sequence = 0;
    }
    const restoring = input.restore;
    const body = `${session} ${++sequence} ${restoring ? 0 : input.buttons} ${restoring ? 1 : 0}`;
    const state = await call('/api/control', {
      method: 'POST', headers: { 'Content-Type': 'text/plain' }, body
    });
    if (version !== generation) return;
    lastControlAt = performance.now();
    if (restoring) input.restore = false;
    if (!input.connected) {
      input.setConnected(true);
      $('connection').textContent = '已连接';
      $('hint').textContent = '按住油门或刹车，松开保持当前值。';
      paintInput();
    }
    if (state.target == null) return;
    $('rpm').textContent = state.rpm ?? '--';
    $('speed').textContent = state.speed ?? '--';
    $('target').textContent = state.target;
    $('progress').value = state.rpm == null ? 0 : Math.min(100, state.rpm * 50 / state.target);
    document.body.classList.toggle('perfect', state.effect);
  } catch (error) {
    if (version !== generation) return;
    if (session || diagnostics) {
      const request = session ? 'control' : 'session';
      const reason = error.status ? `HTTP ${error.status}` :
        error.name === 'AbortError' ? '请求超时' : error.name;
      recordIssue(`${request} · ${reason}`);
    }
    if (!input.connected) {
      disconnect();
      return;
    }
    // Retry once with pedals released. A rejected token needs a new session.
    input.setConnected(false);
    if (error.status === 409) session = 0;
    $('connection').textContent = '正在恢复连接…';
    paintInput();
  }
}
async function loop() {
  const start = performance.now();
  await step();
  setTimeout(loop, Math.max(20, 180 - (performance.now() - start)));
}
loop();
