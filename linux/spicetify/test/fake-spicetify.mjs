// A fake Spicetify that mirrors what the extension touches in Spotify
// 1.3.4.258 (xpui-modules.js, md5 9fad3e4d...):
// - the event emitter: deferred emit, listeners called without try/catch,
//   addListener(type, fn, options) returning an unsubscribe function, and
//   onAddListener/onRemoveListener hooks (LibraryAPI uses them to subscribe
//   update_item {uri} to changes made on other devices);
// - PlayerAPI: getState, getEvents ('update', 'queue_update'), getQueue
//   ({current, queued, nextUp} built like Spotify's Ik()), pause, resume,
//   skipToNext({uri, uid}) with Spotify's S6() fallback (a plain "next" when
//   the song is not found), skipToPrevious, seekTo;
// - LibraryAPI: contains/add/remove with optimistic update_item events,
//   rollback on failure, operation/operation_complete, and the 'update'
//   {list: 'tracks'} event when the Liked Songs count changes;
// - items built like Spotify's I_() for tracks, local files, episodes,
//   audiobook chapters and ads.
// Instead of breaking, a listener that throws is recorded in
// recorder.thrown so tests can assert that nothing was thrown into Spotify.

const tick = () => new Promise((resolve) => setImmediate(resolve));
const delay = (ms) => new Promise((resolve) => setTimeout(resolve, ms));

function makeEvent(type, data) {
  return {
    type,
    data,
    defaultPrevented: false,
    preventDefault() {
      this.defaultPrevented = true;
    },
  };
}

export class SpotifyEmitter {
  constructor(name, recorder) {
    this.name = name;
    this.recorder = recorder;
    this.listeners = new Map();
    this.addHooks = new Map();
    this.removeHooks = new Map();
  }

  addListener(type, fn, options = {}) {
    if (typeof fn !== 'function') return () => {};
    const list = this.listeners.get(type) ?? [];
    if (!list.some((entry) => entry.fn === fn && entry.options.once === options.once)) {
      for (const hook of this.addHooks.get(type) ?? []) hook(makeEvent(type, { listener: fn, options }));
      list.push({ fn, options });
      this.listeners.set(type, list);
    }
    return () => {
      this.removeListener(type, fn, options);
    };
  }

  removeListener(type, fn, options = {}) {
    const list = this.listeners.get(type) ?? [];
    const index = list.findIndex((entry) => entry.fn === fn && entry.options.once === options.once);
    if (index < 0) return this;
    for (const hook of this.removeHooks.get(type) ?? []) hook(makeEvent(type, { listener: fn, options }));
    list.splice(index, 1);
    return this;
  }

  onAddListener(type, hook) {
    this.addHooks.set(type, [...(this.addHooks.get(type) ?? []), hook]);
    return this;
  }

  onRemoveListener(type, hook) {
    this.removeHooks.set(type, [...(this.removeHooks.get(type) ?? []), hook]);
    return this;
  }

  count(type) {
    return (this.listeners.get(type) ?? []).length;
  }

  emit(type, data) {
    const event = makeEvent(type, data);
    setImmediate(() => this.dispatch(event));
    return event;
  }

  emitSync(type, data) {
    const event = makeEvent(type, data);
    this.dispatch(event);
    return event;
  }

  dispatch(event) {
    for (const entry of [...(this.listeners.get(event.type) ?? [])]) {
      try {
        entry.fn.call(this, event);
      } catch (error) {
        this.recorder.thrown.push({ emitter: this.name, type: event.type, error });
      }
      if (entry.options.once) this.removeListener(event.type, entry.fn, entry.options);
    }
  }
}

// ---- items, built like Spotify's I_(contextTrack) ---------------------------

const hex24 = (seed) => {
  let out = '';
  for (const ch of String(seed)) out += ch.charCodeAt(0).toString(16).padStart(2, '0');
  return (out + '0'.repeat(24)).slice(0, 24);
};
export const albumImage = (code, seed) => `spotify:image:ab67616d0000${code}${hex24(seed)}`;
export const showImage = (code, seed) => `spotify:image:ab6765630000${code}${hex24(seed)}`;

function imagesFrom(m) {
  return [
    { url: m.image_url, label: 'standard' },
    { url: m.image_small_url, label: 'small' },
    { url: m.image_large_url, label: 'large' },
    { url: m.image_xlarge_url, label: 'xlarge' },
  ].filter((image) => image.url && image.label);
}

function artistsFrom(m) {
  if (m.artist_name === undefined) return [];
  const list = [{ type: 'artist', uri: m.artist_uri ?? '', name: m.artist_name ?? '' }];
  for (let i = 1; i <= 9; i += 1) {
    if (m[`artist_uri:${i}`] && m[`artist_name:${i}`]) {
      list.push({ type: 'artist', uri: m[`artist_uri:${i}`], name: m[`artist_name:${i}`] });
    } else break;
  }
  return list;
}

const duration = (value) => ({ milliseconds: value ? parseInt(value, 10) : -1 });
const flag = (value) => value?.toLowerCase() === 'true';

export function buildItem({ uri, uid, metadata, provider = 'context' }) {
  const m = metadata;
  const base = { uri, uid, provider: provider || null, metadata: m };
  if (uri.startsWith('spotify:track:') || uri.startsWith('spotify:local:')) {
    return {
      type: 'track', ...base, name: m.title ?? '', mediaType: m['media.type'] ?? 'audio', duration: duration(m.duration),
      album: { type: 'album', uri: m.album_uri ?? '', name: m.album_title ?? '', images: imagesFrom(m) },
      artists: artistsFrom(m), isLocal: flag(m.is_local), isExplicit: flag(m.is_explicit),
      get images() {
        return this.album.images;
      },
    };
  }
  if (uri.startsWith('spotify:episode:')) {
    if (m.is_audiobook_chapter === 'true') {
      const authors = [];
      for (const [key, value] of Object.entries(m)) {
        if (!key.startsWith('author_')) continue;
        const [field, index = 0] = key.split(':');
        authors[Number(index)] ??= { uri: null, name: '' };
        if (field === 'author_name') authors[Number(index)].name = value;
        else if (field === 'author_uri') authors[Number(index)].uri = value;
      }
      return {
        type: 'chapter', ...base, artists: [], name: m.title ?? '', mediaType: 'audio', duration: duration(m.duration),
        book: { type: 'audiobook', uri: m.album_uri ?? '', name: m.album_title ?? '', images: imagesFrom(m), authors: authors.filter((a) => a?.name) },
        get images() {
          return this.book.images;
        },
      };
    }
    return {
      type: 'episode', ...base, artists: [], name: m.title ?? '', mediaType: m['media.type'] ?? 'audio', duration: duration(m.duration),
      show: { type: 'show', uri: m.album_uri ?? '', name: m.album_title ?? '', images: imagesFrom(m) },
      get images() {
        return this.show.images;
      },
    };
  }
  if (uri.startsWith('spotify:ad:')) {
    return {
      type: 'ad', ...base, title: m.title ?? null, advertiser: m.advertiser ?? null, url: m.click_url ?? null, id: m.ad_id ?? null,
      mediaType: 'audio', duration: duration(m.duration), images: imagesFrom(m),
    };
  }
  return {
    type: 'unknown', ...base, uid: uid ?? null, name: m.title ?? '', mediaType: 'audio', duration: duration(m.duration),
    album: { type: 'album', uri: m.album_uri ?? '', name: m.album_title ?? '', images: imagesFrom(m) },
    artists: artistsFrom(m),
    get images() {
      return this.album.images;
    },
  };
}

let uidCounter = 0;
const nextUid = () => `uid${(uidCounter += 1).toString(16).padStart(6, '0')}`;

export function track({ id, title, artists = ['Artist'], album = 'Album', durationMs = 200000, provider = 'context', uid = nextUid(), canAdd = true, inCollection, seed = id }) {
  const metadata = {
    title, album_title: album, album_uri: `spotify:album:${seed}`.slice(0, 36), duration: String(durationMs),
    image_url: albumImage('1e02', seed), image_small_url: albumImage('4851', seed),
    image_large_url: albumImage('b273', seed), image_xlarge_url: albumImage('b273', seed),
    'collection.can_add': String(canAdd), is_local: 'false',
  };
  if (inCollection !== undefined) metadata['collection.in_collection'] = String(inCollection);
  artists.forEach((name, i) => {
    metadata[i ? `artist_name:${i}` : 'artist_name'] = name;
    metadata[i ? `artist_uri:${i}` : 'artist_uri'] = `spotify:artist:a${i}`;
  });
  return buildItem({ uri: `spotify:track:${id}`, uid, metadata, provider });
}

export function localTrack({ title, artist = 'Local Artist', album = 'Local Album', durationMs = 215000, provider = 'context', uid = nextUid() }) {
  const enc = (s) => encodeURIComponent(s).replace(/%20/g, '+');
  return buildItem({
    uri: `spotify:local:${enc(artist)}:${enc(album)}:${enc(title)}:${Math.round(durationMs / 1000)}`,
    uid,
    provider,
    metadata: {
      title, album_title: album, artist_name: artist, duration: String(durationMs), is_local: 'true',
      'collection.can_add': 'false', image_url: 'spotify:localfileimage:%2Fhome%2Fuser%2FMusic%2Fcover.jpg',
    },
  });
}

export function episode({ id, title, show = 'Some Podcast', durationMs = 3600000, provider = 'context', uid = nextUid(), seed = id }) {
  return buildItem({
    uri: `spotify:episode:${id}`,
    uid,
    provider,
    metadata: {
      title, album_title: show, album_uri: 'spotify:show:s1', duration: String(durationMs),
      image_url: showImage('5f1f', seed), image_small_url: showImage('f68d', seed), image_large_url: showImage('ba8a', seed),
    },
  });
}

export function chapter({ id, title, book = 'Some Book', authors = ['Author A'], durationMs = 1800000, provider = 'context', uid = nextUid(), seed = id }) {
  const metadata = {
    title, album_title: book, album_uri: 'spotify:audiobook:b1', duration: String(durationMs), is_audiobook_chapter: 'true',
    image_url: albumImage('1e02', seed),
  };
  authors.forEach((name, i) => {
    metadata[i ? `author_name:${i}` : 'author_name'] = name;
  });
  return buildItem({ uri: `spotify:episode:${id}`, uid, metadata, provider });
}

export function ad({ id, title = 'Ad title', advertiser = 'Advertiser', durationMs = 30000, provider = 'ad', uid = nextUid() }) {
  return buildItem({
    uri: `spotify:ad:${id}`,
    uid,
    provider,
    metadata: { title, advertiser, ad_id: id, click_url: 'https://example.invalid/ad', duration: String(durationMs), image_url: albumImage('1e02', id) },
  });
}

export const delimiter = () => buildItem({ uri: 'spotify:delimiter', uid: nextUid(), metadata: {}, provider: 'context' });

// Spotify's Ik(): drop meta/hidden/restricted/duplicate entries, stop at the
// first delimiter, split the leading provider 'queue' entries off as queued.
function queueState(current, nextTracks) {
  const list = [];
  const seen = new Set();
  for (const entry of nextTracks) {
    const { uid, type, uri, metadata: { hidden, availability_restrictions: restricted } = {} } = entry;
    const isDelimiter = uri === 'spotify:delimiter' || uri === 'spotify:meta:delimiter';
    if (isDelimiter) break;
    const skip = uri.startsWith('spotify:meta:') || hidden === 'true' || (type !== 'unknown' && type !== 'kallax' && restricted) || (uid && seen.has(uid));
    if (skip) continue;
    if (uid) seen.add(uid);
    list.push(entry);
  }
  const split = list.findIndex(({ provider }) => provider !== 'queue');
  return {
    current: current ?? null,
    queued: split === -1 ? list : list.slice(0, split),
    nextUp: split === -1 ? [] : list.slice(split),
  };
}

const commandFailed = (reason) => new Error(`Command failed with code 'FORBIDDEN' and reasons '${reason}'`);

export function createFakeSpotify({ version = '1.3.4.258.gc60b10b0946a', apiDelayMs = 2 } = {}) {
  const recorder = { thrown: [], calls: [], forbidden: [], cosmos: [] };
  // Spotify's lyrics endpoint: track id -> response body, or an Error to throw
  // (Spotify answers 404 for a song without lyrics, which CosmosAsync throws).
  const spotifyLyrics = new Map();
  const playerEvents = new SpotifyEmitter('player', recorder);
  const libraryEvents = new SpotifyEmitter('library', recorder);
  const liked = new Set();
  const subscriptions = new Map(); // update_item {uri} subscriptions (Spotify's aggregator)
  const failures = new Map(); // method -> Error for the next call
  let libraryListeners = 0;
  let state = null;
  let nextTracks = [];
  let containsDelayMs = apiDelayMs;
  let likedCount = 0;

  libraryEvents.onAddListener('update_item', (event) => {
    libraryListeners += 1;
    const uri = event.data.options.uri;
    subscriptions.set(uri, (subscriptions.get(uri) ?? 0) + 1);
  });
  libraryEvents.onRemoveListener('update_item', (event) => {
    libraryListeners -= 1;
    const uri = event.data.options.uri;
    const left = (subscriptions.get(uri) ?? 0) - 1;
    if (left > 0) subscriptions.set(uri, left);
    else subscriptions.delete(uri);
  });
  libraryEvents.onAddListener('update', () => {
    libraryListeners += 1;
  });
  libraryEvents.onRemoveListener('update', () => {
    libraryListeners -= 1;
  });

  // Arguments are copied: objects made inside the extension's vm context have
  // another realm's prototypes and would never deepStrictEqual plain objects.
  const record = (api, method, args) => recorder.calls.push({ api, method, args: JSON.parse(JSON.stringify(args)), at: Date.now() });
  const takeFailure = (method) => {
    const error = failures.get(method);
    failures.delete(method);
    return error;
  };

  function position(now = Date.now()) {
    if (!state) return 0;
    if (state.isPaused) return state.positionAsOfTimestamp;
    return state.positionAsOfTimestamp + (now - state.timestamp) * (state.speed || 1);
  }

  function getQueue() {
    return queueState(state?.item ?? null, nextTracks);
  }

  // A state change as Spotify reports it (from this client or another device).
  function update(patch = {}, { timestamp = Date.now() } = {}) {
    const previousUri = state?.item?.uri;
    state = { ...state, ...patch, timestamp };
    if (state.item && patch.item && patch.duration === undefined) state.duration = patch.item.duration.milliseconds;
    playerEvents.emit('update', state);
    if (state.item?.uri !== previousUri) playerEvents.emit('queue_update', getQueue());
    return state;
  }

  function firstPlayable() {
    return nextTracks.findIndex((entry) => entry.uri !== 'spotify:delimiter' && !entry.uri.startsWith('spotify:meta:'));
  }

  function playIndex(index) {
    const next = nextTracks[index];
    nextTracks = nextTracks.slice(index + 1);
    update({ item: next, positionAsOfTimestamp: 0, isPaused: false });
  }

  const PlayerAPI = {
    getEvents: () => playerEvents,
    getState: () => state,
    getQueue,
    async pause() {
      record('player', 'pause', []);
      await tick();
      const error = takeFailure('pause');
      if (error) throw error;
      if (!state?.isPaused) update({ isPaused: true, positionAsOfTimestamp: position() });
    },
    async resume() {
      record('player', 'resume', []);
      await tick();
      const error = takeFailure('resume');
      if (error) throw error;
      if (state?.isPaused) update({ isPaused: false, positionAsOfTimestamp: position() });
    },
    async skipToNext(target) {
      record('player', 'skipToNext', target === undefined ? [] : [target]);
      await tick();
      const error = takeFailure('skipToNext');
      if (error) throw error;
      let index = -1;
      if (target !== undefined) {
        index = nextTracks.findIndex((entry) => (!target.uid || entry.uid === target.uid) && entry.uri === target.uri);
      }
      if (index < 0) index = firstPlayable(); // Spotify's S6(): not found -> plain next
      if (index < 0) throw commandFailed('no_next_track');
      playIndex(index);
    },
    async skipToPrevious() {
      record('player', 'skipToPrevious', []);
      await tick();
      const error = takeFailure('skipToPrevious');
      if (error) throw error;
      update({ positionAsOfTimestamp: 0 });
    },
    async seekTo(ms) {
      record('player', 'seekTo', [ms]);
      await tick();
      update({ positionAsOfTimestamp: ms });
    },
  };

  function likedCountChanged() {
    if (liked.size === likedCount) return;
    likedCount = liked.size;
    if (libraryListeners > 0) libraryEvents.emit('update', { list: 'tracks' });
  }

  async function changeLibrary(operation, uris, value) {
    if (libraryEvents.emitSync('operation', { operation, uris }).defaultPrevented) return;
    for (const uri of uris) libraryEvents.emit('update_item', { uri, isInLibrary: value });
    await delay(apiDelayMs);
    const error = takeFailure(operation);
    if (error) {
      for (const uri of uris) libraryEvents.emit('update_item', { uri, isInLibrary: !value });
      libraryEvents.emit('operation_complete', { operation, uris, error });
      throw error;
    }
    for (const uri of uris) {
      if (value) liked.add(uri);
      else liked.delete(uri);
    }
    libraryEvents.emit('operation_complete', { operation, uris, error: null });
    likedCountChanged();
  }

  const LibraryAPI = {
    getEvents: () => libraryEvents,
    async contains(...uris) {
      record('library', 'contains', uris);
      await delay(containsDelayMs);
      const error = takeFailure('contains');
      if (error) throw error;
      const result = uris.map((uri) => liked.has(uri));
      uris.forEach((uri, i) => libraryEvents.emit('update_item', { uri, isInLibrary: result[i] }));
      return result;
    },
    containsSync: (uri) => liked.has(uri),
    async add({ uris }) {
      record('library', 'add', [...uris]);
      await changeLibrary('add', uris, true);
    },
    async remove({ uris }) {
      record('library', 'remove', [...uris]);
      await changeLibrary('remove', uris, false);
    },
  };

  const Spicetify = {
    Platform: { PlayerAPI, LibraryAPI, version },
    Player: {
      get data() {
        return state;
      },
      get origin() {
        return PlayerAPI;
      },
      addEventListener() {},
    },
    Config: { version: '2.46.4' },
  };
  // The extension must never use Spicetify.Queue (the raw queue), and
  // CosmosAsync only for Spotify's own lyrics endpoint (CosmosAsync proxies
  // non-Spotify URLs through cors-proxy.spicetify.app).
  const LYRICS_PREFIX = 'https://spclient.wg.spotify.com/color-lyrics/v2/track/';
  const cosmos = {
    async get(url, ...rest) {
      recorder.cosmos.push(url);
      if (typeof url !== 'string' || !url.startsWith(LYRICS_PREFIX) || rest.length) {
        recorder.forbidden.push('CosmosAsync ' + url);
        throw new Error('forbidden');
      }
      await new Promise((resolve) => setTimeout(resolve, apiDelayMs));
      const id = url.slice(LYRICS_PREFIX.length).split('?')[0];
      const body = spotifyLyrics.get(id);
      if (!body) throw new Error('404');
      if (body instanceof Error) throw body;
      return body;
    },
  };
  Object.defineProperty(Spicetify, 'CosmosAsync', { enumerable: true, get: () => cosmos });
  Object.defineProperty(Spicetify, 'Queue', {
    enumerable: true,
    get() {
      recorder.forbidden.push('Queue');
      return undefined;
    },
  });

  return {
    Spicetify,
    PlayerAPI,
    LibraryAPI,
    playerEvents,
    libraryEvents,
    recorder,
    liked,
    subscriptions,
    get state() {
      return state;
    },
    get queue() {
      return nextTracks;
    },
    get libraryListeners() {
      return libraryListeners;
    },
    position,
    update,
    calls: (method) => recorder.calls.filter((call) => call.method === method),
    // Load a song without an event, as when Spotify starts with it.
    load(item, { positionMs = 1000, paused = false, queue = [] } = {}) {
      state = {
        timestamp: Date.now(), context: { uri: 'spotify:playlist:p1' }, item, shuffle: false, smartShuffle: false, repeat: 0,
        speed: 1, positionAsOfTimestamp: positionMs, duration: item ? item.duration.milliseconds : null, hasContext: true,
        isPaused: paused, isBuffering: false, restrictions: { canPause: true, canResume: true, canSeek: true, canSkipPrevious: true, canSkipNext: true },
        previousItems: [], nextItems: [], playbackId: 'pb1', sessionId: 's1',
      };
      nextTracks = [...queue];
    },
    setQueue(list) {
      nextTracks = [...list];
      playerEvents.emit('queue_update', getQueue());
    },
    // The song ends and Spotify moves on by itself.
    advance() {
      const index = firstPlayable();
      if (index >= 0) playIndex(index);
    },
    // A like or unlike made on another device. Spotify forwards it as
    // update_item only for subscribed URIs, and as a Liked Songs list update.
    remoteSetLiked(uri, value, { itemEvent = true, listEvent = true } = {}) {
      if (value) liked.add(uri);
      else liked.delete(uri);
      likedCount = liked.size;
      if (itemEvent && subscriptions.has(uri)) libraryEvents.emit('update_item', { uri, isInLibrary: value });
      if (listEvent && libraryListeners > 0) libraryEvents.emit('update', { list: 'tracks' });
    },
    failNext(method, error = commandFailed('test_failure')) {
      failures.set(method, error);
    },
    setContainsDelay(ms) {
      containsDelayMs = ms;
    },
    setSpotifyLyrics(id, body) {
      spotifyLyrics.set(id, body);
    },
  };
}
