// NAME: EspDesktop Now Playing
// AUTHOR: EspDesktop
// DESCRIPTION: Shows the playing Spotify song on the EspDesktop display. Sends
//   the song, its liked state and the up-next queue to the EspDesktop Linux
//   companion on this computer, runs the display's play/pause, next,
//   previous, like, up-next and seek-bar taps, and fetches a song's lyrics
//   when the display asks for them.
// VERSION: 1.2.0
//
// This file is a template. The companion's installer writes a private copy
// (mode 0600) to ~/.config/spicetify/Extensions/espdesktop-nowplaying.js and
// replaces the two placeholders below with the local port and the shared token.
//
// It talks to ws://127.0.0.1:<port>/spotify. Only when the display asks for a
// song's lyrics does it contact anything else: Spotify's own lyrics endpoint
// (https://spclient.wg.spotify.com/color-lyrics/..., through
// Spicetify.CosmosAsync, which Spotify itself authorises; it is never used for
// any other URL, because it sends non-Spotify URLs through a public proxy) and,
// when Spotify has none, LRCLIB (https://lrclib.net/api/get, with plain fetch
// and a generic client name). One request per song, answers kept for the last
// 20 songs. Protocol and troubleshooting: README.md next to this file in the
// EspDesktop repository (linux/spicetify/).
(function espdesktopNowPlaying() {
  'use strict';

  const PORT_SETTING = '__ESPDESKTOP_PORT__';
  const TOKEN = '__ESPDESKTOP_TOKEN__';

  // 1.1.0: the "seek" command (the display's seek bar), and covers of at least
  // 480 px when Spotify has one (the display shows the cover full screen).
  // 1.2.0: the "lyrics" command (the display's lyrics view).
  const EXT_VERSION = '1.2.0';
  const PROTOCOL_VERSION = 1;
  const LOG_PREFIX = '[espdesktop-nowplaying]';
  const CLOSE_AUTH_REJECTED = 4001;
  const RETRY_MIN_MS = 1000;
  const RETRY_MAX_MS = 30000;
  const RETRY_AFTER_REJECT_MS = 5 * 60 * 1000;
  const CONNECT_TIMEOUT_MS = 10000; // socket open + welcome
  const RESYNC_MS = 15000; // state resend while playing
  const QUEUE_DEBOUNCE_MS = 250;
  const QUEUE_SETTLE_MS = 1500; // second look at the queue after a song change
  const QUEUE_MATCH_TRIES = 4;
  const LIKED_WAIT_MS = 400; // hold a song-change state this long for its liked value
  const LIBRARY_RECHECK_MS = 300;
  const SEEK_JUMP_MS = 1500;
  const SEEK_FOLLOW_UP_MS = 300; // second state after a seek command
  const API_TIMEOUT_MS = 5000;
  const FALLBACK_POLL_MS = 1000;
  const QUEUE_MAX = 10;
  const TEXT_MAX = 256;
  const QUEUE_TEXT_MAX = 160;
  const MAX_INBOUND_CHARS = 65536;
  const LYRICS_URL = 'https://spclient.wg.spotify.com/color-lyrics/v2/track/';
  const LRCLIB_URL = 'https://lrclib.net/api/get';
  const LYRICS_TIMEOUT_MS = 6000; // each source
  const LYRICS_CACHE = 20; // songs
  const LYRICS_MAX_LINES = 600;
  const LYRICS_MAX_TEXT = 300;
  const LYRICS_MAX_CHARS = 60000; // the companion takes messages of up to 64 KB
  const LRCLIB_PAUSE_MS = 60000; // after a 429 without Retry-After
  const SOCKET_OPEN = 1;

  const TRACK_URI = /^spotify:track:[0-9A-Za-z]{22}$/;
  const MEDIA_TYPES = { track: 'track', episode: 'episode', chapter: 'episode', 'podcast-chapter': 'episode', ad: 'ad' };
  // Spotify image ids carry their pixel size in characters 12-15.
  const IMAGE_SIZES = {
    '4851': 64, 'f68d': 64, 'f178': 160, '1e02': 300, '5f1f': 300,
    '5174': 320, 'b273': 640, 'ba8a': 640, 'e5eb': 640,
  };
  const LABEL_SIZES = { small: 64, standard: 300, large: 640, xlarge: 640 };
  const COVER_MIN_PX = 480;
  const COVER_MAX_PX = 640;

  const root = typeof window === 'object' && window ? window : null;
  if (!root || root.__espdesktopNowPlaying) return; // already running

  const warned = new Set();
  function warnOnce(key, ...details) {
    if (warned.has(key)) return;
    warned.add(key);
    try {
      console.warn(LOG_PREFIX, ...details);
    } catch (error) {
      // no console: nothing to report to
    }
  }

  // Spotify's event emitters call listeners without try/catch, so nothing in
  // here may throw back into Spotify.
  function guard(fn) {
    return function guarded(...args) {
      try {
        return fn.apply(this, args);
      } catch (error) {
        warnOnce('internal', 'internal error', error);
        return undefined;
      }
    };
  }

  const port = Number(PORT_SETTING);
  if (!Number.isInteger(port) || port < 1 || port > 65535 || !/^[0-9a-f]{32,128}$/i.test(TOKEN)) {
    root.__espdesktopNowPlaying = Object.freeze({
      version: EXT_VERSION,
      status: () => ({ version: EXT_VERSION, configured: false }),
      stop: () => {},
    });
    warnOnce('config', 'this copy has no port or token; install it from the EspDesktop companion');
    return;
  }
  const SERVER_URL = 'ws://127.0.0.1:' + port + '/spotify';

  let stopped = false;
  let started = false;
  let ws = null;
  let authed = false;
  let authRejected = false;
  let retryMs = RETRY_MIN_MS;
  let nextRetryMs = 0;
  let lastClose = null;
  let lastStateKey = '';
  let lastQueueKey = '';
  let queueForced = false;
  let queueMatchTries = 0;
  let readyPolls = 0;
  let libraryWaits = 0;

  let followedUri = null; // song whose liked state is tracked ('' = nothing playing)
  let followLikeable = false;
  let liked = null; // true | false | null (unknown or not likeable)
  let likedPending = false; // song just changed, waiting briefly for contains()
  let followSeq = 0;
  let unfollow = null;
  let libraryWatch = null;
  let lastSample = null; // {uri, at, pos, rate}: detects seeks

  const timers = {
    ready: null, reconnect: null, watchdog: null, queue: null, queueSettle: null,
    liked: null, library: null, resync: null, poll: null,
  };
  const detach = [];
  const lyricsCache = new Map(); // uri -> {source, synced, lines}, oldest first
  const lyricsAsked = new Map(); // uri -> promise of the answer being fetched
  let lrclibPausedUntil = 0;

  root.__espdesktopNowPlaying = Object.freeze({ version: EXT_VERSION, status: guard(status), stop: guard(stop) });

  // ---- Spotify access -------------------------------------------------------

  function playerApi() {
    const S = root.Spicetify;
    const P = S && S.Platform && S.Platform.PlayerAPI;
    return P && typeof P.getEvents === 'function' && typeof P.getState === 'function' ? P : null;
  }

  function libraryApi() {
    const S = root.Spicetify;
    const L = S && S.Platform && S.Platform.LibraryAPI;
    return L && typeof L.getEvents === 'function' && typeof L.contains === 'function' ? L : null;
  }

  function attempt(key, fn, fallback) {
    try {
      return fn();
    } catch (error) {
      warnOnce('api:' + key, key + ' failed', error);
      return fallback;
    }
  }

  // Runs a Spotify call that may return a promise; rejects on error or timeout
  // and never leaves a rejection unhandled.
  function callApi(fn, timeoutMs) {
    return new Promise((resolve, reject) => {
      let done = false;
      const finish = (ok, value) => {
        if (done) return;
        done = true;
        clearTimeout(timer);
        if (ok) resolve(value);
        else reject(value);
      };
      const timer = setTimeout(() => finish(false, new Error('timeout')), timeoutMs);
      let result;
      try {
        result = fn();
      } catch (error) {
        finish(false, error);
        return;
      }
      Promise.resolve(result).then((value) => finish(true, value), (error) => finish(false, error));
    });
  }

  function listen(api, type, handler, options) {
    const events = attempt('getEvents', () => api.getEvents(), null);
    if (!events || typeof events.addListener !== 'function') return null;
    const fn = guard(handler);
    let off;
    try {
      off = options ? events.addListener(type, fn, options) : events.addListener(type, fn);
    } catch (error) {
      warnOnce('listen:' + type, 'cannot listen for ' + type, error);
      return null;
    }
    let removed = false;
    return () => {
      if (removed) return;
      removed = true;
      attempt('removeListener:' + type, () => {
        if (typeof off === 'function') off();
        else if (options) events.removeListener(type, fn, options);
        else events.removeListener(type, fn);
      });
    };
  }

  function readState() {
    const P = playerApi();
    let s = P ? attempt('getState', () => P.getState(), null) : null;
    if (!s || typeof s !== 'object') {
      const S = root.Spicetify;
      s = attempt('Player.data', () => (S && S.Player ? S.Player.data : null), null);
    }
    return s && typeof s === 'object' ? s : null;
  }

  function itemOf(s) {
    const item = s && s.item;
    return item && typeof item === 'object' ? item : null;
  }

  function currentUri() {
    const item = itemOf(readState());
    return item && typeof item.uri === 'string' ? item.uri : '';
  }

  function readQueue() {
    const P = playerApi();
    if (!P || typeof P.getQueue !== 'function') return null;
    const q = attempt('getQueue', () => P.getQueue(), null);
    return q && typeof q === 'object' ? q : null;
  }

  function spotifyVersion() {
    const S = root.Spicetify;
    const v = S && S.Platform && S.Platform.version;
    return typeof v === 'string' && v ? v.slice(0, 64) : 'unknown';
  }

  // ---- describing songs -----------------------------------------------------

  function text(value, max) {
    if (typeof value !== 'string') return '';
    let s = value.replace(/[\u0000-\u001f\u007f]+/g, ' ').replace(/\s+/g, ' ').trim();
    if (typeof s.toWellFormed === 'function') s = s.toWellFormed();
    if (s.length > max) {
      const points = Array.from(s); // never split a surrogate pair
      if (points.length > max) s = points.slice(0, max).join('');
    }
    return s;
  }

  function joinNames(list) {
    if (!Array.isArray(list)) return '';
    return list.map((entry) => (entry && typeof entry.name === 'string' ? entry.name.trim() : ''))
      .filter(Boolean).join(', ');
  }

  function metadataArtists(m) {
    const names = [];
    if (typeof m.artist_name === 'string' && m.artist_name) names.push(m.artist_name);
    for (let i = 1; i <= 9; i += 1) {
      const name = m['artist_name:' + i];
      if (typeof name !== 'string' || !name) break;
      names.push(name);
    }
    return names.join(', ');
  }

  function metadataOf(item) {
    const m = item && item.metadata;
    return m && typeof m === 'object' ? m : {};
  }

  // Spotify item types: track (also local files), episode, chapter
  // (audiobook), podcast-chapter, ad, kallax, unknown.
  function kindOf(item) {
    const type = typeof item.type === 'string' ? item.type : '';
    if (type === 'track' || type === 'episode' || type === 'chapter' || type === 'podcast-chapter' || type === 'ad') {
      return type;
    }
    const uri = typeof item.uri === 'string' ? item.uri : '';
    if (uri.startsWith('spotify:ad:')) return 'ad';
    if (uri.startsWith('spotify:episode:')) return 'episode';
    if (uri.startsWith('spotify:track:') || uri.startsWith('spotify:local:')) return 'track';
    return 'unknown';
  }

  function describe(item, max) {
    const m = metadataOf(item);
    const kind = kindOf(item);
    const uri = typeof item.uri === 'string' ? item.uri : '';
    let title = text(item.name, max) || text(m.title, max);
    let artist = '';
    let album = '';
    if (kind === 'ad') {
      title = text(item.title, max) || text(m.title, max) || 'Advertisement';
      artist = text(item.advertiser, max) || text(m.advertiser, max);
    } else if (kind === 'episode') {
      artist = text(item.show && item.show.name, max) || text(m.album_title, max);
    } else if (kind === 'chapter') {
      artist = text(joinNames(item.book && item.book.authors), max);
      album = text(item.book && item.book.name, max) || text(m.album_title, max);
    } else if (kind === 'podcast-chapter') {
      artist = text(item.show && item.show.name, max) || text(m.artist_name, max);
      album = text(item.episode && item.episode.name, max) || text(m.album_title, max);
    } else {
      artist = text(joinNames(item.artists), max) || text(metadataArtists(m), max);
      album = text(item.album && item.album.name, max) || text(m.album_title, max);
    }
    const isLocal = item.isLocal === true || uri.startsWith('spotify:local:') || m.is_local === 'true';
    const ms = item.duration && typeof item.duration === 'object' ? Number(item.duration.milliseconds) : NaN;
    const fromMetadata = Number(m.duration);
    const durationMs = ms > 0 ? Math.round(ms) : fromMetadata > 0 ? Math.round(fromMetadata) : 0;
    return { uri, kind, mediaType: MEDIA_TYPES[kind] || 'unknown', title, artist, album, isLocal, durationMs };
  }

  function likeable(item) {
    if (!item || !TRACK_URI.test(typeof item.uri === 'string' ? item.uri : '')) return false;
    if (item.isLocal === true || kindOf(item) !== 'track') return false;
    return metadataOf(item)['collection.can_add'] !== 'false';
  }

  function metadataLiked(item) {
    const v = metadataOf(item)['collection.in_collection'];
    return v === 'true' ? true : v === 'false' ? false : null;
  }

  function imageId(url) {
    if (typeof url !== 'string') return null;
    const match = /^spotify:image:([0-9A-Za-z]{16,80})$/.exec(url)
      || /^https:\/\/(?:i\.scdn\.co|[0-9a-z-]+\.spotifycdn\.com)\/image\/([0-9A-Za-z]{16,80})$/.exec(url);
    return match ? match[1] : null;
  }

  // Cover art as https://i.scdn.co/image/<id>. The display shows it up to
  // 480 px wide, so the smallest image of 480-640 px is preferred (the
  // companion scales it down), then the largest smaller one.
  function coverUrl(item) {
    const found = [];
    const add = (url, label, width) => {
      const id = imageId(url);
      if (!id) return;
      const size = IMAGE_SIZES[id.slice(12, 16).toLowerCase()]
        || (Number(width) > 0 ? Number(width) : LABEL_SIZES[label] || 0);
      found.push({ id, size });
    };
    let images = [];
    try {
      images = Array.isArray(item.images) ? item.images : [];
    } catch (error) {
      images = [];
    }
    for (const image of images) {
      if (image && typeof image === 'object') add(image.url, image.label, image.width);
    }
    const m = metadataOf(item);
    add(m.image_url, 'standard');
    add(m.image_large_url, 'large');
    add(m.image_xlarge_url, 'xlarge');
    add(m.image_small_url, 'small');
    if (!found.length) return null;
    const fitting = found.filter((f) => f.size >= COVER_MIN_PX && f.size <= COVER_MAX_PX).sort((a, b) => a.size - b.size);
    const smaller = found.filter((f) => f.size < COVER_MIN_PX).sort((a, b) => b.size - a.size);
    const best = fitting[0] || smaller[0] || found.sort((a, b) => a.size - b.size)[0];
    return 'https://i.scdn.co/image/' + best.id;
  }

  // ---- position -------------------------------------------------------------

  function rateOf(s) {
    const v = Number(s.speed);
    return v > 0 && v < 100 ? v : 1;
  }

  // Position at `now`, extrapolated from Spotify's last report. A report from
  // the future (another device's clock) is never wound back.
  function rawPosition(s, now) {
    let pos = Number(s.positionAsOfTimestamp);
    if (!Number.isFinite(pos) || pos < 0) pos = 0;
    const stamp = Number(s.timestamp);
    if (s.isPaused === false && Number.isFinite(stamp) && stamp > 0) {
      const elapsed = now - stamp;
      if (elapsed > 0 && elapsed < 86400000) pos += elapsed * rateOf(s);
    }
    return pos;
  }

  function detectJump(s, uri) {
    if (!s || !uri) {
      lastSample = null;
      return false;
    }
    const now = Date.now();
    const pos = rawPosition(s, now);
    const rate = s.isPaused === false ? rateOf(s) : 0;
    let jumped = false;
    if (lastSample && lastSample.uri === uri) {
      const predicted = lastSample.pos + (now - lastSample.at) * lastSample.rate;
      jumped = Math.abs(pos - predicted) > SEEK_JUMP_MS;
    }
    lastSample = { uri, at: now, pos, rate };
    return jumped;
  }

  // ---- messages -------------------------------------------------------------

  function buildState() {
    const s = readState();
    const item = itemOf(s);
    const ts = Date.now();
    if (!item) {
      return {
        type: 'state', uri: '', title: '', artist: '', album: '', durationMs: 0, positionMs: 0,
        isPlaying: false, liked: null, imageUrl: null, mediaType: 'unknown', isLocal: false, ts,
      };
    }
    const d = describe(item, TEXT_MAX);
    const reported = Number(s.duration);
    const durationMs = reported > 0 ? Math.round(reported) : d.durationMs;
    let positionMs = Math.round(rawPosition(s, ts));
    if (durationMs > 0 && positionMs > durationMs) positionMs = durationMs;
    return {
      type: 'state',
      uri: d.uri,
      title: d.title,
      artist: d.artist,
      album: d.album,
      durationMs,
      positionMs,
      isPlaying: s.isPaused === false,
      liked: d.uri && d.uri === followedUri && followLikeable ? liked : null,
      imageUrl: d.isLocal ? null : coverUrl(item),
      mediaType: d.mediaType,
      isLocal: d.isLocal,
      ts,
    };
  }

  function upcoming(q) {
    const list = [];
    for (const part of [q && q.queued, q && q.nextUp]) {
      if (!Array.isArray(part)) continue;
      for (const entry of part) {
        if (!entry || typeof entry !== 'object' || typeof entry.uri !== 'string' || !entry.uri) continue;
        if (entry.uri.startsWith('spotify:delimiter') || entry.uri.startsWith('spotify:meta:')) continue;
        if (kindOf(entry) === 'ad') continue;
        list.push(entry);
      }
    }
    return list;
  }

  function queueOwner(q) {
    const current = q && q.current;
    return current && typeof current.uri === 'string' ? current.uri : currentUri();
  }

  function buildQueue() {
    const q = readQueue();
    const all = upcoming(q);
    return {
      type: 'queue',
      uri: queueOwner(q),
      items: all.slice(0, QUEUE_MAX).map((entry) => {
        const d = describe(entry, QUEUE_TEXT_MAX);
        return {
          uri: d.uri,
          uid: typeof entry.uid === 'string' ? entry.uid : '',
          title: d.title,
          artist: d.artist,
          durationMs: d.durationMs,
        };
      }),
      total: all.length,
    };
  }

  function send(message) {
    const sock = ws;
    if (!sock || !authed || sock.readyState !== SOCKET_OPEN) return false;
    try {
      sock.send(JSON.stringify(message));
      return true;
    } catch (error) {
      warnOnce('send', 'send failed', error);
      return false;
    }
  }

  function sendState(force) {
    if (!authed) return false;
    const state = buildState();
    const key = JSON.stringify([state.uri, state.title, state.artist, state.album, state.durationMs,
      state.isPlaying, state.liked, state.imageUrl, state.mediaType, state.isLocal]);
    if (!force && key === lastStateKey) return false;
    if (!send(state)) return false;
    lastStateKey = key;
    return true;
  }

  function sendQueue(force) {
    if (!authed) return false;
    const queue = buildQueue();
    const key = JSON.stringify([queue.uri, queue.items, queue.total]);
    if (!force && !queueForced && key === lastQueueKey) return false;
    if (!send(queue)) return false;
    lastQueueKey = key;
    queueForced = false;
    return true;
  }

  // State, then queue, both sent even when unchanged (after the welcome and
  // on request_state). A song whose liked value is still being read sends its
  // state from settleLiked/setLiked, and the queue follows it.
  function fullSync() {
    if (likedPending) {
      queueForced = true;
      scheduleQueue(false);
      return;
    }
    sendState(true);
    sendQueue(true);
  }

  function scheduleQueue(afterSongChange) {
    if (stopped) return;
    if (afterSongChange) {
      queueMatchTries = 0;
      clearTimeout(timers.queueSettle);
      timers.queueSettle = setTimeout(guard(() => {
        timers.queueSettle = null;
        if (!likedPending) sendQueue(false);
      }), QUEUE_SETTLE_MS);
    }
    clearTimeout(timers.queue);
    timers.queue = setTimeout(guard(flushQueue), QUEUE_DEBOUNCE_MS);
  }

  // Sends the queue once it belongs to the song in the player state, and only
  // after that song's state went out.
  function flushQueue() {
    timers.queue = null;
    if (stopped) return;
    if (likedPending) {
      timers.queue = setTimeout(guard(flushQueue), 100);
      return;
    }
    if (queueOwner(readQueue()) !== currentUri() && queueMatchTries < QUEUE_MATCH_TRIES) {
      queueMatchTries += 1;
      timers.queue = setTimeout(guard(flushQueue), QUEUE_DEBOUNCE_MS);
      return;
    }
    queueMatchTries = 0;
    sendQueue(false);
  }

  // ---- liked state ----------------------------------------------------------

  function follow(uri, item) {
    followSeq += 1;
    const seq = followSeq;
    if (unfollow) {
      const off = unfollow;
      unfollow = null;
      off();
    }
    clearTimeout(timers.liked);
    timers.liked = null;
    followedUri = uri;
    followLikeable = false;
    liked = null;
    likedPending = false;
    if (!likeable(item)) return;
    const L = libraryApi();
    if (!L) return;
    attachLibraryWatch(L);
    followLikeable = true;
    // The {uri} option is what subscribes this song to likes made on other
    // devices (Spotify's own heart button listens the same way).
    unfollow = listen(L, 'update_item', (event) => {
      const data = event && event.data;
      if (seq !== followSeq || !data || data.uri !== uri || typeof data.isInLibrary !== 'boolean') return;
      setLiked(data.isInLibrary);
    }, { uri });
    likedPending = true;
    timers.liked = setTimeout(guard(() => {
      timers.liked = null;
      if (seq === followSeq) settleLiked(item);
    }), LIKED_WAIT_MS);
    callApi(() => L.contains(uri), API_TIMEOUT_MS).then(guard((result) => {
      if (seq !== followSeq) return;
      if (Array.isArray(result) && typeof result[0] === 'boolean') setLiked(result[0]);
      else settleLiked(item);
    }), guard((error) => {
      warnOnce('contains', 'cannot read the liked state', error);
      if (seq === followSeq) settleLiked(item);
    }));
  }

  function setLiked(value) {
    const wasPending = likedPending;
    likedPending = false;
    clearTimeout(timers.liked);
    timers.liked = null;
    if (liked === value && !wasPending) return;
    liked = value;
    sendState(wasPending);
  }

  // contains() was slow or failed: fall back to the liked flag Spotify cached
  // in the song's metadata, then send the held state.
  function settleLiked(item) {
    if (!likedPending) return;
    likedPending = false;
    clearTimeout(timers.liked);
    timers.liked = null;
    if (liked === null) liked = metadataLiked(item);
    sendState(true);
  }

  // Backup for likes made elsewhere: when the Liked Songs list changes, ask
  // again for the current song.
  function attachLibraryWatch(L) {
    if (libraryWatch) return;
    libraryWatch = listen(L, 'update', (event) => {
      const data = event && event.data;
      if (data && typeof data === 'object' && data.list && data.list !== 'tracks') return;
      clearTimeout(timers.library);
      timers.library = setTimeout(guard(recheckLiked), LIBRARY_RECHECK_MS);
    });
    if (libraryWatch) detach.push(libraryWatch);
  }

  function recheckLiked() {
    timers.library = null;
    const L = libraryApi();
    const uri = followedUri;
    const seq = followSeq;
    if (!L || !uri || !followLikeable) return;
    callApi(() => L.contains(uri), API_TIMEOUT_MS).then(guard((result) => {
      if (seq === followSeq && Array.isArray(result) && typeof result[0] === 'boolean') setLiked(result[0]);
    }), () => {});
  }

  // ---- player events --------------------------------------------------------

  function onPlayerUpdate(event) {
    if (stopped) return;
    let s = readState();
    if (!s && event && event.data && typeof event.data === 'object') s = event.data;
    const item = itemOf(s);
    const uri = item && typeof item.uri === 'string' ? item.uri : '';
    const songChanged = uri !== followedUri;
    if (songChanged) {
      follow(uri, item);
      scheduleQueue(true);
    }
    const jumped = detectJump(s, uri);
    if (likedPending) return; // the new song's state goes out once its liked value is known
    sendState(songChanged || jumped);
  }

  function resyncTick() {
    if (!authed || likedPending) return;
    const s = readState();
    if (itemOf(s) && s.isPaused === false) sendState(true);
  }

  // ---- lyrics ---------------------------------------------------------------

  function lyricLine(text, t) {
    const line = { text: typeof text === 'string' ? text.replace(/[\u0000-\u001f\u007f]+/g, ' ').trim() : '' };
    if (line.text.length > LYRICS_MAX_TEXT) line.text = Array.from(line.text).slice(0, LYRICS_MAX_TEXT).join('');
    if (t !== undefined) line.t = t;
    return line;
  }

  const NO_LYRICS = Object.freeze({ source: 'none', synced: false, lines: [] });

  // Spotify's own lyrics, the way Spicetify's lyrics-plus app reads them.
  async function spotifyLyrics(uri) {
    const S = root.Spicetify;
    const cosmos = S && S.CosmosAsync;
    if (!cosmos || typeof cosmos.get !== 'function') return null;
    const id = uri.split(':')[2];
    let body;
    try {
      body = await callApi(() => cosmos.get(LYRICS_URL + id + '?format=json&vocalRemoval=false&market=from_token'),
        LYRICS_TIMEOUT_MS);
    } catch (error) {
      return null; // none, not allowed, or a timeout: try LRCLIB
    }
    const lyrics = body && typeof body === 'object' ? body.lyrics : null;
    const raw = lyrics && Array.isArray(lyrics.lines) ? lyrics.lines : [];
    if (!raw.length) return null;
    const synced = lyrics.syncType === 'LINE_SYNCED';
    const lines = [];
    for (const entry of raw.slice(0, LYRICS_MAX_LINES)) {
      if (!entry || typeof entry !== 'object') continue;
      const start = Number(entry.startTimeMs);
      lines.push(lyricLine(entry.words, synced && Number.isFinite(start) && start >= 0 ? Math.round(start) : undefined));
    }
    return lines.length ? { source: 'spotify', synced, lines } : null;
  }

  // "[mm:ss.xx] words" lines; several stamps on one line repeat it.
  function parseLrc(text) {
    const lines = [];
    for (const row of String(text).split(/\r?\n/)) {
      const stamps = [];
      let rest = row;
      let match;
      while ((match = /^\[(\d{1,3}):(\d{1,2})(?:[.:](\d{1,3}))?\]/.exec(rest))) {
        const fraction = (match[3] || '0').padEnd(3, '0').slice(0, 3);
        stamps.push(Number(match[1]) * 60000 + Number(match[2]) * 1000 + Number(fraction));
        rest = rest.slice(match[0].length);
      }
      for (const t of stamps) lines.push(lyricLine(rest, t));
      if (lines.length >= LYRICS_MAX_LINES) break;
    }
    lines.sort((a, b) => a.t - b.t);
    return lines;
  }

  // LRCLIB, when Spotify has nothing. One request per song; a 429 pauses it.
  async function lrclibLyrics(track) {
    const get = root.fetch;
    if (typeof get !== 'function' || !track.title || !track.artist || Date.now() < lrclibPausedUntil) return null;
    const query = [
      ['artist_name', track.artist], ['track_name', track.title], ['album_name', track.album],
      ['duration', String(Math.round(track.durationMs / 1000))],
    ].filter(([, value]) => value).map(([key, value]) => key + '=' + encodeURIComponent(value)).join('&');
    const Abort = root.AbortController;
    const controller = typeof Abort === 'function' ? new Abort() : null;
    let response;
    try {
      response = await callApi(() => get(LRCLIB_URL + '?' + query, {
        headers: { 'x-user-agent': 'espdesktop-nowplaying/' + EXT_VERSION },
        signal: controller ? controller.signal : undefined,
        credentials: 'omit',
      }), LYRICS_TIMEOUT_MS);
    } catch (error) {
      if (controller) attempt('abort', () => controller.abort());
      return { failed: true };
    }
    if (!response || typeof response.status !== 'number') return { failed: true };
    if (response.status === 404) return NO_LYRICS;
    if (response.status === 429) {
      const header = response.headers && typeof response.headers.get === 'function'
        ? Number(response.headers.get('retry-after')) : NaN;
      lrclibPausedUntil = Date.now() + (Number.isFinite(header) && header > 0 ? Math.min(header, 3600) * 1000 : LRCLIB_PAUSE_MS);
      return { failed: true };
    }
    if (response.status !== 200) return { failed: true };
    let body;
    try {
      body = await callApi(() => response.json(), LYRICS_TIMEOUT_MS);
    } catch (error) {
      return { failed: true };
    }
    if (!body || typeof body !== 'object' || body.instrumental === true) return NO_LYRICS;
    if (typeof body.syncedLyrics === 'string' && body.syncedLyrics.trim()) {
      const lines = parseLrc(body.syncedLyrics);
      if (lines.length) return { source: 'lrclib', synced: true, lines };
    }
    if (typeof body.plainLyrics === 'string' && body.plainLyrics.trim()) {
      const lines = body.plainLyrics.split(/\r?\n/).slice(0, LYRICS_MAX_LINES).map((row) => lyricLine(row));
      return { source: 'lrclib', synced: false, lines };
    }
    return NO_LYRICS;
  }

  function remember(uri, answer) {
    lyricsCache.delete(uri);
    lyricsCache.set(uri, answer);
    while (lyricsCache.size > LYRICS_CACHE) lyricsCache.delete(lyricsCache.keys().next().value);
  }

  // The answer for a track: cached, already being fetched, or fetched now.
  function findLyrics(track) {
    const cached = lyricsCache.get(track.uri);
    if (cached) {
      remember(track.uri, cached);
      return Promise.resolve(cached);
    }
    if (lyricsAsked.has(track.uri)) return lyricsAsked.get(track.uri);
    const job = (async () => {
      const spotify = await spotifyLyrics(track.uri);
      if (spotify) {
        remember(track.uri, spotify);
        return spotify;
      }
      const lrclib = await lrclibLyrics(track);
      if (lrclib && !lrclib.failed) {
        remember(track.uri, lrclib);
        return lrclib;
      }
      return NO_LYRICS; // a failure is not remembered: the next ask tries again
    })().finally(() => lyricsAsked.delete(track.uri));
    lyricsAsked.set(track.uri, job);
    return job;
  }

  // The lyrics message, kept under the companion's message size.
  function lyricsMessage(id, uri, answer) {
    const message = { type: 'lyrics', id, uri, source: answer.source, synced: answer.synced, lines: answer.lines.slice() };
    while (message.lines.length && JSON.stringify(message).length > LYRICS_MAX_CHARS) {
      message.lines.length = Math.floor(message.lines.length * 0.9);
    }
    return message;
  }

  // ---- commands from the display ---------------------------------------------

  function findQueueItem(itemUri, uid, index) {
    const all = upcoming(readQueue());
    const wantUid = typeof uid === 'string' && uid ? uid : null;
    let hit = wantUid ? all.find((entry) => entry.uri === itemUri && entry.uid === wantUid) : null;
    if (!hit && Number.isInteger(index) && index >= 0 && index < all.length && all[index].uri === itemUri) {
      hit = all[index];
    }
    if (!hit) hit = all.find((entry) => entry.uri === itemUri) || null;
    if (!hit) return null;
    return { uri: hit.uri, uid: typeof hit.uid === 'string' && hit.uid ? hit.uid : null };
  }

  // Returns '' on success or a short error code.
  async function perform(msg) {
    const P = playerApi();
    if (!P) return 'player_unavailable';
    switch (msg.action) {
      case 'play_pause': {
        const s = readState();
        if (itemOf(s) && s.isPaused === false) await callApi(() => P.pause(), API_TIMEOUT_MS);
        else await callApi(() => P.resume(), API_TIMEOUT_MS);
        return '';
      }
      case 'next':
        await callApi(() => P.skipToNext(), API_TIMEOUT_MS);
        return '';
      case 'previous': // restarts the song when it is a few seconds in, like Spotify's button
        await callApi(() => P.skipToPrevious(), API_TIMEOUT_MS);
        return '';
      case 'like':
      case 'unlike': {
        // Acts on the song the display showed, which may no longer be playing.
        const uri = msg.uri;
        if (typeof uri !== 'string' || !uri) return 'bad_request';
        if (!TRACK_URI.test(uri)) return 'not_likeable';
        const L = libraryApi();
        if (!L || typeof L.add !== 'function' || typeof L.remove !== 'function') return 'library_unavailable';
        const want = msg.action === 'like';
        await callApi(() => (want ? L.add({ uris: [uri] }) : L.remove({ uris: [uri] })), API_TIMEOUT_MS);
        if (uri === followedUri && followLikeable) setLiked(want);
        return '';
      }
      case 'seek': {
        // The display's seek bar: whole milliseconds from the start of the song.
        const ms = msg.positionMs;
        if (!Number.isInteger(ms) || ms < 0 || ms > 86400000) return 'bad_request';
        const s = readState();
        if (!itemOf(s)) return 'no_track';
        const reported = Number(s.duration);
        const target = reported > 0 ? Math.min(ms, Math.round(reported)) : ms;
        if (typeof P.seekTo === 'function') {
          await callApi(() => P.seekTo(target), API_TIMEOUT_MS);
        } else {
          // Spicetify.Player.seek() reads a value up to 1 as a fraction of the
          // song, so 1 ms would mean "the end": send 0 for it.
          const S = root.Spicetify;
          if (!S || !S.Player || typeof S.Player.seek !== 'function') return 'player_unavailable';
          await callApi(() => S.Player.seek(target <= 1 ? 0 : target), API_TIMEOUT_MS);
        }
        // The new position goes back at once, not with the next resync: now,
        // and once more a moment later in case Spotify had not updated its
        // own state yet (its update event sends the jump too; an extra state
        // is harmless, a missing one leaves the display's knob in doubt).
        sendState(true);
        setTimeout(guard(() => { if (!stopped) sendState(true); }), SEEK_FOLLOW_UP_MS);
        return '';
      }
      case 'lyrics': {
        // Only Spotify catalogue songs have lyrics; local files, podcasts and
        // ads get "none" without asking anyone.
        const uri = msg.uri;
        if (typeof uri !== 'string' || !uri) return 'bad_request';
        const track = {
          uri,
          title: text(msg.title, TEXT_MAX),
          artist: text(msg.artist, TEXT_MAX),
          album: text(msg.album, TEXT_MAX),
          durationMs: Number.isFinite(msg.durationMs) && msg.durationMs > 0 ? msg.durationMs : 0,
        };
        const answer = TRACK_URI.test(uri) ? await findLyrics(track) : NO_LYRICS;
        send(lyricsMessage(Number.isInteger(msg.id) ? msg.id : null, uri, answer));
        return '';
      }
      case 'play_queue_item': {
        if (typeof msg.itemUri !== 'string' || !msg.itemUri) return 'bad_request';
        // skipToNext({uri, uid}) is what Spotify's own queue rows call. It does
        // a plain "next" when the song is not in the queue, so check first.
        const target = findQueueItem(msg.itemUri, msg.uid, msg.index);
        if (!target) return 'not_in_queue';
        await callApi(() => P.skipToNext({ uri: target.uri, uid: target.uid }), API_TIMEOUT_MS);
        return '';
      }
      default:
        return 'unknown_action';
    }
  }

  async function runCommand(msg) {
    const id = Number.isInteger(msg.id) ? msg.id : null;
    let error = 'failed';
    try {
      const code = await perform(msg);
      if (typeof code === 'string') error = code;
    } catch (failure) {
      const reason = failure && typeof failure.message === 'string' ? failure.message : String(failure);
      error = reason.slice(0, 200) || 'failed';
    }
    send({ type: 'result', id, ok: error === '', error });
  }

  // ---- connection -----------------------------------------------------------

  function onMessage(event) {
    const data = event && event.data;
    if (typeof data !== 'string' || data.length > MAX_INBOUND_CHARS) return;
    let msg;
    try {
      msg = JSON.parse(data);
    } catch (error) {
      return;
    }
    if (!msg || typeof msg !== 'object' || Array.isArray(msg)) return;
    if (!authed) {
      if (msg.type === 'welcome') onWelcome();
      return;
    }
    if (msg.type === 'command') {
      runCommand(msg).catch(() => {});
    } else if (msg.type === 'request_state') {
      fullSync();
    }
  }

  function onWelcome() {
    authed = true;
    authRejected = false;
    retryMs = RETRY_MIN_MS;
    nextRetryMs = 0;
    clearTimeout(timers.watchdog);
    timers.watchdog = null;
    lastStateKey = '';
    lastQueueKey = '';
    fullSync();
  }

  function onClose(event) {
    clearTimeout(timers.watchdog);
    timers.watchdog = null;
    ws = null;
    authed = false;
    const code = event ? Number(event.code) : 0;
    lastClose = {
      code: Number.isFinite(code) ? code : 0,
      reason: event && typeof event.reason === 'string' ? event.reason.slice(0, 120) : '',
      at: Date.now(),
    };
    if (code === CLOSE_AUTH_REJECTED) {
      // A wrong token cannot fix itself until the extension is reinstalled, so
      // retry slowly instead of every 30 s.
      authRejected = true;
      warnOnce('auth', 'the EspDesktop companion rejected this copy\'s token (close 4001); '
        + 'reinstall the Spotify extension from the companion');
      scheduleReconnect(RETRY_AFTER_REJECT_MS);
      return;
    }
    scheduleReconnect();
  }

  function scheduleReconnect(fixedDelay) {
    if (stopped) return;
    clearTimeout(timers.reconnect);
    let delay = fixedDelay;
    if (delay === undefined) {
      delay = retryMs;
      retryMs = Math.min(retryMs * 2, RETRY_MAX_MS);
    }
    nextRetryMs = delay;
    timers.reconnect = setTimeout(guard(connect), delay);
  }

  function connect() {
    timers.reconnect = null;
    if (stopped) return;
    let sock;
    try {
      sock = new WebSocket(SERVER_URL);
    } catch (error) {
      warnOnce('socket', 'cannot open the local connection', error);
      scheduleReconnect();
      return;
    }
    ws = sock;
    authed = false;
    clearTimeout(timers.watchdog);
    timers.watchdog = setTimeout(guard(() => {
      timers.watchdog = null;
      if (ws !== sock || authed) return;
      ws = null; // its close event is ignored from here on
      try {
        sock.close();
      } catch (error) {
        // already closing
      }
      scheduleReconnect();
    }), CONNECT_TIMEOUT_MS);
    sock.onopen = guard(() => {
      if (ws !== sock) return;
      sock.send(JSON.stringify({ type: 'hello', token: TOKEN, version: PROTOCOL_VERSION, spotifyVersion: spotifyVersion() }));
    });
    sock.onmessage = guard((event) => {
      if (ws === sock) onMessage(event);
    });
    sock.onerror = () => {}; // a close event follows
    sock.onclose = guard((event) => {
      if (ws === sock) onClose(event);
    });
  }

  // ---- lifecycle ------------------------------------------------------------

  function start() {
    if (started || stopped) return;
    started = true;
    const P = playerApi();
    const offUpdate = listen(P, 'update', onPlayerUpdate); // song, play/pause, seek
    const offQueue = listen(P, 'queue_update', () => scheduleQueue(false));
    if (offUpdate) detach.push(offUpdate);
    if (offQueue) detach.push(offQueue);
    if (!offUpdate || !offQueue) {
      timers.poll = setInterval(guard(() => {
        if (!offUpdate) onPlayerUpdate(null);
        if (!offQueue && !likedPending) sendQueue(false);
      }), FALLBACK_POLL_MS);
    }
    const L = libraryApi();
    if (L) attachLibraryWatch(L);
    timers.resync = setInterval(guard(resyncTick), RESYNC_MS);
    try {
      root.addEventListener('pagehide', onPageHide);
    } catch (error) {
      // no window events
    }
    onPlayerUpdate(null); // Spotify sends no event for the song loaded at startup
    connect();
  }

  // Spicetify fills Spicetify.Platform some time after extensions load.
  function waitForSpotify() {
    timers.ready = null;
    if (stopped) return;
    if (playerApi()) {
      // LibraryAPI normally arrives together with PlayerAPI; start without
      // likes if it is still missing after 5 s.
      if (libraryApi() || libraryWaits >= 50) {
        start();
        return;
      }
      libraryWaits += 1;
      timers.ready = setTimeout(guard(waitForSpotify), 100);
      return;
    }
    readyPolls += 1;
    if (readyPolls === 150) { // about a minute
      warnOnce('ready', 'Spicetify.Platform.PlayerAPI is still missing; is expose_apis enabled in Spicetify? Still waiting');
    }
    const delay = readyPolls < 100 ? 100 : readyPolls < 300 ? 1000 : 5000;
    timers.ready = setTimeout(guard(waitForSpotify), delay);
  }

  const onPageHide = guard(() => stop());

  function stop() {
    if (stopped) return;
    stopped = true;
    for (const name of Object.keys(timers)) {
      clearTimeout(timers[name]);
      clearInterval(timers[name]);
      timers[name] = null;
    }
    followSeq += 1;
    likedPending = false;
    if (unfollow) {
      const off = unfollow;
      unfollow = null;
      off();
    }
    while (detach.length) detach.pop()();
    const sock = ws;
    ws = null;
    authed = false;
    if (sock) {
      try {
        sock.close(1000, 'stopped');
      } catch (error) {
        // already closed
      }
    }
    try {
      root.removeEventListener('pagehide', onPageHide);
    } catch (error) {
      // no window events
    }
  }

  function status() {
    return {
      version: EXT_VERSION,
      configured: true,
      started,
      stopped,
      connected: !!ws && ws.readyState === SOCKET_OPEN,
      authed,
      authRejected,
      nextRetryMs,
      lastClose: lastClose ? { ...lastClose } : null,
      uri: followedUri || '',
      liked: followLikeable ? liked : null,
    };
  }

  guard(waitForSpotify)();
})();
