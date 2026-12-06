// Loads the extension the way Spotify does: a classic script run in a page
// global with `window`, `WebSocket` and `Spicetify`. Each load gets its own
// node:vm context, so tests do not share state. The WebSocket sends the Origin
// header Spotify's page sends; timers are tracked (and can run faster with
// timeScale) and console output is captured.

import { readFileSync } from 'node:fs';
import vm from 'node:vm';

export const SPOTIFY_ORIGIN = 'https://xpui.app.spotify.com';
export const TEMPLATE_PATH = new URL('../espdesktop-nowplaying.js', import.meta.url);
export const TEMPLATE = readFileSync(TEMPLATE_PATH, 'utf8');

// What the companion's installer does: replace each placeholder once.
export function fillTemplate(code, { port, token }) {
  return code.replace('__ESPDESKTOP_PORT__', String(port)).replace('__ESPDESKTOP_TOKEN__', token);
}

export function loadExtension(code, { Spicetify, timeScale = 1, origin = SPOTIFY_ORIGIN, fetch = undefined } = {}) {
  const timeouts = new Set();
  const intervals = new Set();
  const sockets = [];
  const logs = [];
  const errors = []; // exceptions that escaped into a timer callback
  const windowListeners = [];
  const scale = (ms) => Math.max(0, (Number(ms) || 0) * timeScale);
  const run = (fn, args) => {
    try {
      fn(...args);
    } catch (error) {
      errors.push(error);
    }
  };

  class BrowserWebSocket extends WebSocket {
    constructor(url, protocols) {
      super(url, protocols === undefined ? { headers: { Origin: origin } } : { protocols, headers: { Origin: origin } });
      this.createdAt = Date.now();
      sockets.push(this);
    }
  }

  const logger = (level) => (...args) => logs.push({ level, args });
  const context = {
    console: { log: logger('log'), info: logger('info'), warn: logger('warn'), error: logger('error'), debug: logger('debug') },
    setTimeout(fn, ms, ...args) {
      const handle = setTimeout(() => {
        timeouts.delete(handle);
        run(fn, args);
      }, scale(ms));
      timeouts.add(handle);
      return handle;
    },
    clearTimeout(handle) {
      if (!handle) return;
      timeouts.delete(handle);
      intervals.delete(handle);
      clearTimeout(handle);
    },
    setInterval(fn, ms, ...args) {
      const handle = setInterval(() => run(fn, args), scale(ms));
      intervals.add(handle);
      return handle;
    },
    clearInterval(handle) {
      if (!handle) return;
      intervals.delete(handle);
      timeouts.delete(handle);
      clearInterval(handle);
    },
    WebSocket: BrowserWebSocket,
    addEventListener(type, fn) {
      windowListeners.push({ type, fn });
    },
    removeEventListener(type, fn) {
      const index = windowListeners.findIndex((entry) => entry.type === type && entry.fn === fn);
      if (index >= 0) windowListeners.splice(index, 1);
    },
    Spicetify,
    // The page's fetch, only when a test gives one (the extension uses it for
    // LRCLIB alone).
    ...(fetch ? { fetch, AbortController } : {}),
  };
  context.window = context;
  vm.createContext(context);

  const load = () => vm.runInContext(code, context, { filename: 'espdesktop-nowplaying.js' });
  load();

  return {
    context,
    sockets,
    logs,
    errors,
    windowListeners,
    load,
    get handle() {
      return context.__espdesktopNowPlaying;
    },
    status() {
      return context.__espdesktopNowPlaying?.status();
    },
    setSpicetify(value) {
      context.Spicetify = value;
    },
    fireWindowEvent(type) {
      for (const entry of [...windowListeners]) if (entry.type === type) run(entry.fn, [{ type }]);
    },
    warnings() {
      return logs.filter((entry) => entry.level === 'warn' || entry.level === 'error');
    },
    pendingTimers() {
      return timeouts.size + intervals.size;
    },
    dispose() {
      try {
        context.__espdesktopNowPlaying?.stop();
      } catch (error) {
        errors.push(error);
      }
      for (const handle of timeouts) clearTimeout(handle);
      for (const handle of intervals) clearInterval(handle);
      timeouts.clear();
      intervals.clear();
      for (const socket of sockets) {
        try {
          socket.close();
        } catch {
          // already closed
        }
      }
    },
  };
}
