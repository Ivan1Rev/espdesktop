// Tests for espdesktop-nowplaying.js. Run from the repository root with:
//   node --test linux/spicetify/test/
// Each test loads a filled copy of the template into its own page-like
// context with a fake Spicetify (fake-spicetify.mjs) and talks to it through
// a stand-in for the companion's local WebSocket server (companion-stub.mjs).

import assert from 'node:assert/strict';
import net from 'node:net';
import { describe, test } from 'node:test';
import vm from 'node:vm';

import { CompanionStub } from './companion-stub.mjs';
import { ad, albumImage, chapter, createFakeSpotify, delimiter, episode, localTrack, showImage, track } from './fake-spicetify.mjs';
import { TEMPLATE, fillTemplate, loadExtension } from './sandbox.mjs';

const TOKEN = 'a3'.repeat(32);
const SPOTIFY_VERSION = '1.3.4.258.gc60b10b0946a';
const HELLO_KEYS = ['type', 'token', 'version', 'spotifyVersion'];
const STATE_KEYS = ['type', 'uri', 'title', 'artist', 'album', 'durationMs', 'positionMs', 'isPlaying', 'liked', 'imageUrl', 'mediaType', 'isLocal', 'ts'];
const QUEUE_KEYS = ['type', 'uri', 'items', 'total'];
const QUEUE_ITEM_KEYS = ['uri', 'uid', 'title', 'artist', 'durationMs'];
const RESULT_KEYS = ['type', 'id', 'ok', 'error'];

const escaped = [];
process.on('unhandledRejection', (reason) => escaped.push(reason));
process.on('uncaughtException', (error) => escaped.push(error));

const sleep = (ms) => new Promise((resolve) => setTimeout(resolve, ms));
const tid = (name) => `${name}`.padEnd(22, '0').slice(0, 22); // a 22-character track id
const cdn = (spotifyImage) => `https://i.scdn.co/image/${spotifyImage.slice('spotify:image:'.length)}`;

async function waitUntil(check, { timeoutMs = 3000, what = 'condition' } = {}) {
  const end = Date.now() + timeoutMs;
  for (;;) {
    const value = check();
    if (value) return value;
    if (Date.now() > end) throw new Error(`timed out after ${timeoutMs} ms waiting for ${what}`);
    await sleep(3);
  }
}

function freePort() {
  return new Promise((resolve, reject) => {
    const server = net.createServer();
    server.once('error', reject);
    server.listen(0, '127.0.0.1', () => {
      const { port } = server.address();
      server.close(() => resolve(port));
    });
  });
}

// A playing song A (not liked) with B (queued by the user, liked), a podcast
// episode and C up next; D sits behind the queue delimiter.
function standardSession(fake) {
  const songA = track({ id: tid('SongA'), title: 'Song A', artists: ['Artist 1', 'Artist 2'], album: 'Album A', durationMs: 200000 });
  const songB = track({ id: tid('SongB'), title: 'Song B', artists: ['Artist 3'], album: 'Album B', durationMs: 180000, provider: 'queue' });
  const ep = episode({ id: tid('Episode1'), title: 'Episode 1', show: 'Some Podcast' });
  const songC = track({ id: tid('SongC'), title: 'Song C', artists: ['Artist 4'], album: 'Album C', durationMs: 240000 });
  const songD = track({ id: tid('SongD'), title: 'Song D', artists: ['Artist 5'], album: 'Album D' });
  fake.load(songA, { positionMs: 1000, queue: [songB, ep, songC, delimiter(), songD] });
  fake.liked.add(songB.uri);
  return { songA, songB, ep, songC, songD };
}

async function setup(t, options = {}) {
  const {
    token = TOKEN, serverToken = token, timeScale = 1, server: serverOptions = {}, startServer = true,
    spicetify = true, prepare = standardSession, fetch = undefined,
  } = options;
  const fake = createFakeSpotify();
  const songs = prepare(fake) ?? {};
  const server = new CompanionStub({ token: serverToken, ...serverOptions });
  const port = startServer ? await server.start() : await freePort();
  server.port = port;
  const ext = loadExtension(fillTemplate(TEMPLATE, { port, token }), { Spicetify: spicetify ? fake.Spicetify : undefined, timeScale, fetch });
  const env = { fake, server, ext, port, songs, escapedBefore: escaped.length };
  t.after(async () => {
    ext.dispose();
    await server.stop();
  });
  return env;
}

// Waits for the welcome sync (state, then queue).
async function synced(env) {
  const state = await env.server.waitFor((m) => m.type === 'state', { what: 'first state' });
  const queue = await env.server.waitFor((m) => m.type === 'queue', { what: 'first queue' });
  return { state, queue };
}

function assertClean(env, { warnings = 0 } = {}) {
  assert.deepEqual(env.fake.recorder.thrown, [], 'nothing was thrown into Spotify event listeners');
  assert.deepEqual(env.ext.errors, [], 'nothing was thrown out of a timer callback');
  assert.deepEqual(env.fake.recorder.forbidden, [], 'Spicetify.CosmosAsync and Spicetify.Queue were never touched');
  assert.deepEqual(escaped.slice(env.escapedBefore), [], 'no unhandled rejections or exceptions');
  const logged = env.ext.warnings().map((entry) => entry.args.map(String).join(' '));
  assert.equal(logged.length, warnings, `console warnings: ${JSON.stringify(logged)}`);
  assert.equal(env.ext.logs.length, warnings, 'nothing else was written to the console');
}

describe('template', () => {
  test('has one port and one token placeholder and parses before and after filling', () => {
    const count = (needle) => TEMPLATE.split(needle).length - 1;
    assert.equal(count('__ESPDESKTOP_PORT__'), 1);
    assert.equal(count('__ESPDESKTOP_TOKEN__'), 1);
    assert.doesNotThrow(() => new vm.Script(TEMPLATE, { filename: 'template.js' }));
    const filled = fillTemplate(TEMPLATE, { port: 24848, token: TOKEN });
    assert.doesNotThrow(() => new vm.Script(filled, { filename: 'filled.js' }));
    assert.ok(!filled.includes('__ESPDESKTOP_'));
  });

  test('opens only ws://127.0.0.1, and for lyrics only Spotify\'s lyrics endpoint and LRCLIB', () => {
    const code = TEMPLATE.split('\n').filter((line) => !line.trim().startsWith('//')).join('\n');
    assert.equal(code.match(/new WebSocket\(/g)?.length, 1);
    assert.match(code, /const SERVER_URL = 'ws:\/\/127\.0\.0\.1:' \+ port \+ '\/spotify';/);
    assert.doesNotMatch(code, /\bfetch\s*\(|XMLHttpRequest|Spicetify\.Queue|sendBeacon|EventSource|\beval\s*\(|new Function/);
    // CosmosAsync once, for Spotify's own lyrics URL only; the page's fetch once, for LRCLIB only.
    assert.equal(code.match(/CosmosAsync/g)?.length, 1);
    assert.equal(code.match(/cosmos\.get\(/g)?.length, 1);
    assert.match(code, /cosmos\.get\(LYRICS_URL \+ id \+ /);
    assert.match(code, /const LYRICS_URL = 'https:\/\/spclient\.wg\.spotify\.com\/color-lyrics\/v2\/track\/';/);
    assert.equal(code.match(/root\.fetch/g)?.length, 1);
    assert.equal(code.match(/\bget\(LRCLIB_URL/g)?.length, 1);
    assert.match(code, /const LRCLIB_URL = 'https:\/\/lrclib\.net\/api\/get';/);
  });

  test('an unfilled copy stays idle and warns once', async (t) => {
    const fake = createFakeSpotify();
    standardSession(fake);
    const ext = loadExtension(TEMPLATE, { Spicetify: fake.Spicetify });
    t.after(() => ext.dispose());
    await sleep(300);
    assert.equal(ext.sockets.length, 0);
    assert.equal(ext.status().configured, false);
    assert.equal(fake.playerEvents.count('update'), 0);
    assert.equal(ext.warnings().length, 1);
    assert.match(ext.warnings()[0].args.join(' '), /install it from the EspDesktop companion/);
  });
});

describe('connection', () => {
  test('waits for Spicetify, then sends hello with the token first', async (t) => {
    const env = await setup(t, { spicetify: false });
    await sleep(350);
    assert.equal(env.ext.sockets.length, 0, 'no connection before Spotify is ready');
    env.ext.setSpicetify({ Platform: { version: SPOTIFY_VERSION } }); // Platform not filled in yet
    await sleep(250);
    assert.equal(env.ext.sockets.length, 0);
    env.ext.setSpicetify(env.fake.Spicetify);
    const hello = await env.server.waitFor((m) => m.type === 'hello', { what: 'hello' });
    assert.deepEqual(Object.keys(hello), HELLO_KEYS);
    assert.deepEqual(hello, { type: 'hello', token: TOKEN, version: 1, spotifyVersion: SPOTIFY_VERSION });
    assert.equal(env.server.received[0].message.type, 'hello');
    assert.deepEqual(env.server.handshakes[0], { url: '/spotify', origin: 'https://xpui.app.spotify.com', host: `127.0.0.1:${env.port}` });
    await synced(env);
    assertClean(env);
  });

  test('after the welcome sends the playing song with its liked state, then the queue', async (t) => {
    const env = await setup(t);
    const { songA, songB, ep, songC } = env.songs;
    const { state, queue } = await synced(env);
    assert.deepEqual(Object.keys(state), STATE_KEYS);
    assert.deepEqual({ ...state, positionMs: 0, ts: 0 }, {
      type: 'state', uri: songA.uri, title: 'Song A', artist: 'Artist 1, Artist 2', album: 'Album A', durationMs: 200000,
      positionMs: 0, isPlaying: true, liked: false, imageUrl: cdn(albumImage('b273', tid('SongA'))), mediaType: 'track',
      isLocal: false, ts: 0,
    });
    assert.ok(Math.abs(state.ts - Date.now()) < 1000, 'ts is the sampling time');
    assert.ok(Math.abs(state.positionMs - env.fake.position(state.ts)) <= 2, `positionMs ${state.positionMs} matches ts`);
    assert.deepEqual(Object.keys(queue), QUEUE_KEYS);
    assert.deepEqual(queue, {
      type: 'queue',
      uri: songA.uri,
      items: [
        { uri: songB.uri, uid: songB.uid, title: 'Song B', artist: 'Artist 3', durationMs: 180000 },
        { uri: ep.uri, uid: ep.uid, title: 'Episode 1', artist: 'Some Podcast', durationMs: 3600000 },
        { uri: songC.uri, uid: songC.uid, title: 'Song C', artist: 'Artist 4', durationMs: 240000 },
      ],
      total: 3,
    });
    for (const item of queue.items) assert.deepEqual(Object.keys(item), QUEUE_ITEM_KEYS);
    await sleep(600);
    assert.deepEqual(env.server.received.map((entry) => entry.message.type), ['hello', 'state', 'queue'], 'no extra or liked:null state');
    assert.deepEqual([...env.fake.subscriptions.keys()], [songA.uri], 'follows likes for the playing song only');
    assertClean(env);
  });

  test('reconnects after the companion restarts, answering its pings', async (t) => {
    const env = await setup(t, { server: { pingMs: 100 } });
    await synced(env);
    await sleep(350);
    assert.ok(env.server.pongs >= 2, `pongs: ${env.server.pongs}`);

    await env.server.stop({ code: 1001 });
    await waitUntil(() => env.ext.status().lastClose?.code === 1001, { what: 'close 1001' });
    assert.equal(env.ext.status().nextRetryMs, 1000);
    let since = env.server.mark();
    await env.server.start(env.port);
    const hello = await env.server.waitFor((m) => m.type === 'hello', { since, timeoutMs: 4000, what: 'hello after restart' });
    assert.equal(hello.token, TOKEN);
    await env.server.waitFor((m) => m.type === 'state', { since, what: 'state after restart' });
    await env.server.waitFor((m) => m.type === 'queue', { since, what: 'queue after restart' });
    assert.equal(env.ext.sockets.length, 2);

    // Lost without a close frame: the backoff restarted at 1 s after the welcome.
    await env.server.stop({ abrupt: true });
    await waitUntil(() => env.ext.status().lastClose?.code === 1006, { what: 'close 1006' });
    assert.equal(env.ext.status().nextRetryMs, 1000);
    since = env.server.mark();
    await env.server.start(env.port);
    await env.server.waitFor((m) => m.type === 'state', { since, timeoutMs: 4000, what: 'state after second restart' });
    assert.equal(env.ext.status().connected, true);
    assertClean(env);
  });

  test('backs off 1 s, 2 s, 4 s ... up to 30 s while the companion is down', async (t) => {
    const scale = 0.04;
    const env = await setup(t, { startServer: false, timeScale: scale });
    const seen = [];
    const deadline = Date.now() + 10000;
    while (seen.length < 8 && Date.now() < deadline) {
      const sockets = env.ext.sockets;
      const status = env.ext.status();
      const last = sockets[sockets.length - 1];
      if (sockets.length > seen.length && status.lastClose && last && status.lastClose.at >= last.createdAt) {
        seen.push(status.nextRetryMs);
      }
      await sleep(1);
    }
    assert.deepEqual(seen, [1000, 2000, 4000, 8000, 16000, 30000, 30000, 30000]);
    const gaps = env.ext.sockets.slice(1, 8).map((socket, i) => socket.createdAt - env.ext.sockets[i].createdAt);
    [1000, 2000, 4000, 8000, 16000, 30000, 30000].forEach((ms, i) => {
      assert.ok(gaps[i] >= ms * scale * 0.8, `gap ${i} was ${gaps[i]} ms, expected about ${ms * scale}`);
    });
    assertClean(env);
  });

  test('wrong token: close 4001, one warning, slow retry, recovers once the token matches', async (t) => {
    const env = await setup(t, { serverToken: 'b4'.repeat(32), timeScale: 0.01 });
    await waitUntil(() => env.ext.status().lastClose?.code === 4001, { what: 'close 4001' });
    assert.equal(env.server.rejected, 1);
    assert.equal(env.ext.status().authRejected, true);
    assert.equal(env.ext.status().nextRetryMs, 300000, 'waits 5 minutes instead of 1 s');
    await sleep(1200); // ~120 s scaled: the normal backoff would have retried several times
    assert.equal(env.ext.sockets.length, 1);
    assert.equal(env.ext.warnings().length, 1);
    assert.match(env.ext.warnings()[0].args.join(' '), /rejected .*4001/);

    env.server.token = TOKEN; // e.g. the extension copy was reinstalled with the companion's token
    await env.server.waitFor((m) => m.type === 'state', { timeoutMs: 5000, what: 'state after the slow retry' });
    assert.equal(env.ext.status().authRejected, false);
    assert.equal(env.ext.sockets.length, 2);
    assertClean(env, { warnings: 1 });
  });

  test('warns once if Spicetify never gets ready, and still starts when it does', async (t) => {
    const env = await setup(t, { spicetify: false, timeScale: 0.01 }); // the warning comes after ~60 s
    await waitUntil(() => env.ext.warnings().length === 1, { what: 'the readiness warning' });
    assert.match(env.ext.warnings()[0].args.join(' '), /expose_apis/);
    assert.equal(env.ext.sockets.length, 0);
    env.ext.setSpicetify(env.fake.Spicetify);
    await synced(env);
    assertClean(env, { warnings: 1 });
  });

  test('ignores commands before the welcome and drops a connection that is never welcomed', async (t) => {
    const env = await setup(t, { timeScale: 0.05, server: { welcome: false } });
    await env.server.waitFor((m) => m.type === 'hello', { what: 'hello' });
    env.server.authedPeer().sendJson({ type: 'command', id: 1, action: 'next' });
    await sleep(100);
    assert.equal(env.fake.calls('skipToNext').length, 0);
    assert.equal(env.server.messages('result').length, 0);
    await waitUntil(() => env.server.connections >= 2, { timeoutMs: 3000, what: 'a second connection' });
    assertClean(env);
  });

  test('runs once per page and stops cleanly on pagehide', async (t) => {
    const env = await setup(t);
    await synced(env);
    env.ext.load(); // injected a second time
    await sleep(300);
    assert.equal(env.server.connections, 1);
    assert.equal(env.fake.playerEvents.count('update'), 1);
    assert.equal(env.fake.playerEvents.count('queue_update'), 1);

    env.ext.fireWindowEvent('pagehide');
    await waitUntil(() => env.server.peers.size === 0, { what: 'socket closed' });
    assert.equal(env.fake.playerEvents.count('update'), 0);
    assert.equal(env.fake.playerEvents.count('queue_update'), 0);
    assert.equal(env.fake.libraryEvents.count('update_item'), 0);
    assert.equal(env.fake.libraryEvents.count('update'), 0);
    assert.equal(env.fake.subscriptions.size, 0);
    await sleep(1300);
    assert.equal(env.server.connections, 1, 'no reconnect after stopping');
    assert.equal(env.ext.status().stopped, true);
    assert.equal(env.ext.pendingTimers(), 0);
    assertClean(env);
  });
});

describe('state', () => {
  test('song change: one state with the new song and its liked value, then its queue', async (t) => {
    const env = await setup(t);
    const { songB, ep, songC } = env.songs;
    await synced(env);
    const since = env.server.mark();
    env.fake.advance(); // A ends, Spotify plays B
    const state = await env.server.waitFor((m) => m.type === 'state' && m.uri === songB.uri, { since, what: 'state for B' });
    assert.equal(state.title, 'Song B');
    assert.equal(state.liked, true);
    assert.equal(state.isPlaying, true);
    assert.ok(state.positionMs < 1000);
    const queue = await env.server.waitFor((m) => m.type === 'queue' && m.uri === songB.uri, { since, what: 'queue for B' });
    assert.deepEqual(queue.items.map((item) => item.uri), [ep.uri, songC.uri]);
    assert.equal(queue.total, 2);
    await sleep(400);
    assert.deepEqual(env.server.messages(null, since).map((m) => m.type), ['state', 'queue']);
    assert.deepEqual([...env.fake.subscriptions.keys()], [songB.uri], 'like subscription moved to B');
    assertClean(env);
  });

  test('holds a new song\'s state until its liked value is known, for at most 400 ms', async (t) => {
    const env = await setup(t);
    const { fake, server } = env;
    const { songB } = env.songs;
    await synced(env);

    fake.setContainsDelay(150);
    let since = server.mark();
    fake.advance(); // B starts
    await sleep(50);
    fake.update({ isPaused: true, positionAsOfTimestamp: fake.position() }); // paused while contains() runs
    const state = await server.waitFor((m) => m.type === 'state' && m.uri === songB.uri, { since, what: 'state for B' });
    assert.equal(state.liked, true);
    assert.equal(state.isPlaying, false, 'the held state is the latest one');
    await sleep(300);
    assert.deepEqual(server.messages(null, since).map((m) => m.type), ['state', 'queue']);

    // contains() does not answer in time: Spotify's cached flag is used after 400 ms.
    fake.setContainsDelay(2000);
    const cached = track({ id: tid('Cached'), title: 'Cached', inCollection: true });
    since = server.mark();
    const started = Date.now();
    fake.update({ item: cached, positionAsOfTimestamp: 0, isPaused: false });
    const held = await server.waitFor((m) => m.type === 'state' && m.uri === cached.uri, { since, what: 'state for the cached song' });
    const waited = Date.now() - started;
    assert.ok(waited >= 350 && waited < 1000, `waited ${waited} ms`);
    assert.equal(held.liked, true);
    assertClean(env);
  });

  test('play, pause and seek update the state; updates that change nothing send nothing', async (t) => {
    const env = await setup(t);
    const { fake, server } = env;
    await synced(env);

    let since = server.mark();
    fake.update({ positionAsOfTimestamp: fake.position() }); // a fresh report, same position
    await sleep(200);
    assert.equal(server.messages('state', since).length, 0);

    since = server.mark();
    fake.update({ isPaused: true, positionAsOfTimestamp: fake.position() }); // paused in Spotify or on the phone
    const paused = await server.waitFor((m) => m.type === 'state' && m.isPlaying === false, { since, what: 'paused state' });
    since = server.mark();
    fake.update({ isBuffering: false });
    await sleep(200);
    assert.equal(server.messages('state', since).length, 0);

    fake.update({ isPaused: false, positionAsOfTimestamp: paused.positionMs });
    const resumed = await server.waitFor((m) => m.type === 'state' && m.isPlaying, { since, what: 'playing state' });
    assert.ok(Math.abs(resumed.positionMs - paused.positionMs) < 100);

    since = server.mark();
    fake.update({ positionAsOfTimestamp: 60000 }); // seek
    const seeked = await server.waitFor((m) => m.type === 'state', { since, what: 'state after seek' });
    assert.ok(seeked.positionMs >= 60000 && seeked.positionMs < 60200, `positionMs ${seeked.positionMs}`);

    since = server.mark();
    fake.update({ isPaused: true, positionAsOfTimestamp: 61000 });
    await server.waitFor((m) => m.type === 'state' && !m.isPlaying, { since, what: 'paused at 61 s' });
    since = server.mark();
    fake.update({ positionAsOfTimestamp: 120000 }); // seek while paused
    const pausedSeek = await server.waitFor((m) => m.type === 'state', { since, what: 'state after paused seek' });
    assert.equal(pausedSeek.positionMs, 120000);
    assert.equal(pausedSeek.isPlaying, false);
    assertClean(env);
  });

  test('liked state follows Spotify, other devices and the Liked Songs list', async (t) => {
    const env = await setup(t);
    const { fake, server } = env;
    const { songA, songB } = env.songs;
    await synced(env);

    let since = server.mark();
    await fake.LibraryAPI.add({ uris: [songA.uri] }); // liked in the Spotify window
    await server.waitFor((m) => m.type === 'state' && m.liked === true, { since, what: 'liked: true' });

    since = server.mark();
    fake.remoteSetLiked(songA.uri, false, { itemEvent: true, listEvent: false }); // phone, via update_item {uri}
    await server.waitFor((m) => m.type === 'state' && m.liked === false, { since, what: 'liked: false from the phone' });

    since = server.mark();
    fake.remoteSetLiked(songA.uri, true, { itemEvent: false, listEvent: true }); // only the list changed
    await server.waitFor((m) => m.type === 'state' && m.liked === true, { since, what: 'liked: true from the list update' });
    assert.deepEqual([...fake.subscriptions.keys()], [songA.uri]);

    since = server.mark();
    fake.advance();
    await server.waitFor((m) => m.type === 'state' && m.uri === songB.uri, { since, what: 'state for B' });
    assert.deepEqual([...fake.subscriptions.keys()], [songB.uri]);

    since = server.mark();
    fake.advance(); // the podcast episode: not likeable
    const episodeState = await server.waitFor((m) => m.type === 'state' && m.mediaType === 'episode', { since, what: 'episode state' });
    assert.equal(episodeState.liked, null);
    assert.equal(fake.subscriptions.size, 0);
    assertClean(env);
  });

  test('queue: at most 10 rows, total counts every upcoming song, changes are sent', async (t) => {
    const songs = Array.from({ length: 15 }, (_, i) => track({ id: tid(`Q${i}`), title: `Queued ${i}`, artists: [`Band ${i}`] }));
    const later = track({ id: tid('Later'), title: 'Behind the delimiter' });
    const env = await setup(t, {
      prepare: (fake) => {
        fake.load(track({ id: tid('Now'), title: 'Now' }), { queue: [...songs, delimiter(), later] });
      },
    });
    const { queue } = await synced(env);
    assert.equal(queue.items.length, 10);
    assert.equal(queue.total, 15);
    assert.deepEqual(queue.items.map((item) => item.title), songs.slice(0, 10).map((song) => song.name));

    let since = env.server.mark();
    const added = track({ id: tid('Added'), title: 'Added to queue', provider: 'queue' });
    env.fake.setQueue([added, ...songs, delimiter(), later]); // the user queued a song in Spotify
    const changed = await env.server.waitFor((m) => m.type === 'queue', { since, what: 'changed queue' });
    assert.equal(changed.items[0].title, 'Added to queue');
    assert.equal(changed.total, 16);

    since = env.server.mark();
    env.fake.setQueue([added, ...songs, delimiter(), later]); // same queue again
    await sleep(500);
    assert.equal(env.server.messages('queue', since).length, 0);
    assertClean(env);
  });

  test('resends the state every 15 s while playing and stays quiet while paused', async (t) => {
    const env = await setup(t, { timeScale: 0.02 }); // 15 s -> 300 ms
    const { songA } = env.songs;
    await synced(env);
    let since = env.server.mark();
    await sleep(1000);
    const beats = env.server.messages('state', since);
    assert.ok(beats.length >= 2 && beats.length <= 4, `resyncs: ${beats.length}`);
    for (const beat of beats) {
      assert.equal(beat.uri, songA.uri);
      assert.equal(beat.isPlaying, true);
    }
    assert.ok(beats.at(-1).positionMs > beats[0].positionMs);

    env.fake.update({ isPaused: true, positionAsOfTimestamp: env.fake.position() });
    await env.server.waitFor((m) => m.type === 'state' && !m.isPlaying, { since, what: 'paused state' });
    since = env.server.mark();
    await sleep(1000);
    assert.equal(env.server.messages('state', since).length, 0);
    assertClean(env);
  });

  test('ads, podcasts, audiobooks and local files', async (t) => {
    const items = {};
    const env = await setup(t, {
      prepare: (fake) => {
        items.ad = ad({ id: 'ad0001' });
        items.local = localTrack({ title: 'Home Recording', artist: 'Local Artist', album: 'Local Album' });
        items.episode = episode({ id: tid('Episode9'), title: 'Episode 9', show: 'Some Podcast' });
        items.chapter = chapter({ id: tid('Chapter1'), title: 'Chapter 1', book: 'Some Book', authors: ['Author A', 'Author B'] });
        items.song = track({ id: tid('After'), title: 'After', artists: ['Band'] });
        fake.load(items.ad, { queue: [ad({ id: 'ad0002' }), items.local, items.episode, items.chapter, items.song] });
        return items;
      },
    });
    const { fake, server } = env;
    const { state, queue } = await synced(env);
    assert.equal(state.mediaType, 'ad');
    assert.equal(state.title, 'Ad title');
    assert.equal(state.artist, 'Advertiser');
    assert.equal(state.album, '');
    assert.equal(state.liked, null);
    assert.equal(state.isLocal, false);
    assert.ok(state.imageUrl === null || state.imageUrl.startsWith('https://i.scdn.co/image/'));
    assert.equal(queue.total, 4, 'the queued ad is left out');
    assert.deepEqual(queue.items.map((item) => [item.title, item.artist]), [
      ['Home Recording', 'Local Artist'], ['Episode 9', 'Some Podcast'], ['Chapter 1', 'Author A, Author B'], ['After', 'Band'],
    ]);

    let since = server.mark();
    fake.advance(); // the second ad
    await server.waitFor((m) => m.type === 'state' && m.mediaType === 'ad' && m.uri.endsWith('ad0002'), { since, what: 'second ad' });
    since = server.mark();
    fake.advance();
    const local = await server.waitFor((m) => m.type === 'state' && m.isLocal, { since, what: 'local file state' });
    assert.deepEqual({ ...local, positionMs: 0, ts: 0 }, {
      type: 'state', uri: items.local.uri, title: 'Home Recording', artist: 'Local Artist', album: 'Local Album', durationMs: 215000,
      positionMs: 0, isPlaying: true, liked: null, imageUrl: null, mediaType: 'track', isLocal: true, ts: 0,
    });
    assert.equal(fake.subscriptions.size, 0);
    assert.equal(fake.calls('contains').filter((call) => call.args.includes(items.local.uri)).length, 0);

    since = server.mark();
    fake.advance();
    const podcast = await server.waitFor((m) => m.type === 'state' && m.mediaType === 'episode', { since, what: 'episode state' });
    assert.equal(podcast.title, 'Episode 9');
    assert.equal(podcast.artist, 'Some Podcast');
    assert.equal(podcast.album, '');
    assert.equal(podcast.liked, null);
    assert.equal(podcast.imageUrl, cdn(showImage('ba8a', tid('Episode9'))), 'picks the 640 px image (the display shows 480 px)');

    since = server.mark();
    fake.advance();
    const book = await server.waitFor((m) => m.type === 'state' && m.title === 'Chapter 1', { since, what: 'audiobook state' });
    assert.equal(book.mediaType, 'episode');
    assert.equal(book.artist, 'Author A, Author B');
    assert.equal(book.album, 'Some Book');
    assert.equal(book.liked, null);
    assertClean(env);
  });

  test('Spotify Connect: follows another device, never winds its clock back, empty state when playback stops', async (t) => {
    const env = await setup(t);
    const { fake, server } = env;
    const { songC } = env.songs;
    await synced(env);

    let since = server.mark();
    fake.update({ item: songC, positionAsOfTimestamp: 10000, isPaused: false }, { timestamp: Date.now() + 3000 });
    const remote = await server.waitFor((m) => m.type === 'state' && m.uri === songC.uri, { since, what: 'remote song' });
    assert.equal(remote.positionMs, 10000);
    assert.equal(remote.isPlaying, true);

    since = server.mark();
    fake.update({ positionAsOfTimestamp: 999999, isPaused: true });
    const capped = await server.waitFor((m) => m.type === 'state' && !m.isPlaying, { since, what: 'paused remote state' });
    assert.equal(capped.positionMs, 240000, 'capped at the duration');

    const result = await server.command('play_pause');
    assert.equal(result.ok, true);
    assert.equal(fake.calls('resume').length, 1);

    since = server.mark();
    fake.update({ item: null, isPaused: true }); // playback stopped / device gone
    const empty = await server.waitFor((m) => m.type === 'state' && m.uri === '', { since, what: 'empty state' });
    assert.deepEqual(empty, {
      type: 'state', uri: '', title: '', artist: '', album: '', durationMs: 0, positionMs: 0, isPlaying: false,
      liked: null, imageUrl: null, mediaType: 'unknown', isLocal: false, ts: empty.ts,
    });
    assert.equal(fake.subscriptions.size, 0);
    assertClean(env);
  });

  test('never throws into Spotify when its APIs misbehave', async (t) => {
    const env = await setup(t, {
      prepare: (fake) => {
        const weird = {
          type: 'track', uri: `spotify:track:${tid('Weird')}`, uid: 'w1', name: 'Weird\nTitle', metadata: null, artists: 'oops',
          duration: { milliseconds: 'x' }, album: null,
          get images() {
            throw new Error('images exploded');
          },
        };
        fake.load(weird);
        fake.PlayerAPI.getQueue = () => {
          throw new Error('queue exploded');
        };
        fake.LibraryAPI.contains = async () => {
          throw new Error('offline');
        };
      },
    });
    const { fake, server } = env;
    const { state, queue } = await synced(env);
    assert.equal(state.title, 'Weird Title');
    assert.equal(state.artist, '');
    assert.equal(state.durationMs, 0);
    assert.equal(state.imageUrl, null);
    assert.equal(state.liked, null);
    assert.deepEqual(queue.items, []);
    assert.equal(queue.total, 0);

    fake.playerEvents.emit('update', null);
    fake.playerEvents.emit('queue_update', 'junk');
    fake.libraryEvents.emit('update_item', null);
    fake.libraryEvents.emit('update_item', { uri: 42, isInLibrary: 'yes' });
    fake.libraryEvents.emit('update', 42);
    await sleep(600);
    const result = await server.command('play_pause');
    assert.equal(result.ok, true);
    assertClean(env, { warnings: 2 }); // "getQueue failed" and "cannot read the liked state", once each
  });
});

describe('commands', () => {
  test('play_pause, next and previous', async (t) => {
    const env = await setup(t);
    const { fake, server } = env;
    const { songB } = env.songs;
    await synced(env);

    let since = server.mark();
    let result = await server.command('play_pause');
    assert.deepEqual(Object.keys(result), RESULT_KEYS);
    assert.deepEqual(result, { type: 'result', id: result.id, ok: true, error: '' });
    assert.equal(fake.calls('pause').length, 1);
    await server.waitFor((m) => m.type === 'state' && m.isPlaying === false, { since, what: 'paused state' });

    since = server.mark();
    result = await server.command('play_pause');
    assert.equal(result.ok, true);
    assert.equal(fake.calls('resume').length, 1);
    await server.waitFor((m) => m.type === 'state' && m.isPlaying === true, { since, what: 'playing state' });

    since = server.mark();
    result = await server.command('next');
    assert.equal(result.ok, true);
    assert.deepEqual(fake.calls('skipToNext').at(-1).args, []);
    await server.waitFor((m) => m.type === 'state' && m.uri === songB.uri, { since, what: 'state for B' });

    fake.update({ positionAsOfTimestamp: 50000 });
    await server.waitFor((m) => m.type === 'state' && m.positionMs >= 50000, { since, what: 'B at 50 s' });
    since = server.mark();
    result = await server.command('previous');
    assert.equal(result.ok, true);
    assert.equal(fake.calls('skipToPrevious').length, 1);
    const restarted = await server.waitFor((m) => m.type === 'state', { since, what: 'restarted state' });
    assert.ok(restarted.positionMs < 500);
    assertClean(env);
  });

  test('seek moves the song and reports the new position at once', async (t) => {
    const env = await setup(t);
    const { fake, server } = env;
    const { songA } = env.songs;
    await synced(env);

    let since = server.mark();
    let result = await server.command('seek', { positionMs: 150000 });
    assert.deepEqual(result, { type: 'result', id: result.id, ok: true, error: '' });
    assert.deepEqual(fake.calls('seekTo').at(-1).args, [150000]);
    const moved = await server.waitFor((m) => m.type === 'state', { since, what: 'state after the seek' });
    assert.equal(moved.uri, songA.uri);
    assert.ok(moved.positionMs >= 150000 && moved.positionMs < 152000, 'the new position: ' + moved.positionMs);

    // The start of the song, and a position past its end (it is 200 s long).
    result = await server.command('seek', { positionMs: 0 });
    assert.equal(result.ok, true);
    assert.deepEqual(fake.calls('seekTo').at(-1).args, [0]);
    result = await server.command('seek', { positionMs: 999999 });
    assert.equal(result.ok, true);
    assert.deepEqual(fake.calls('seekTo').at(-1).args, [200000]);

    // Not whole milliseconds in range: refused, Spotify is not asked.
    const seeks = fake.calls('seekTo').length;
    for (const positionMs of [undefined, null, -1, 1.5, '5000', 86400001, true]) {
      result = await server.command('seek', { positionMs });
      assert.deepEqual({ ok: result.ok, error: result.error }, { ok: false, error: 'bad_request' }, String(positionMs));
    }
    assert.equal(fake.calls('seekTo').length, seeks);
    assertClean(env);
  });

  test('like and unlike change the song they name, even after the song changed', async (t) => {
    const env = await setup(t);
    const { fake, server } = env;
    const { songA, songB, ep } = env.songs;
    await synced(env);

    let since = server.mark();
    let result = await server.command('like', { uri: songA.uri });
    assert.deepEqual(result, { type: 'result', id: result.id, ok: true, error: '' });
    assert.deepEqual(fake.calls('add').at(-1).args, [songA.uri]);
    await server.waitFor((m) => m.type === 'state' && m.liked === true, { since, what: 'liked state' });

    since = server.mark();
    result = await server.command('unlike', { uri: songA.uri });
    assert.equal(result.ok, true);
    assert.deepEqual(fake.calls('remove').at(-1).args, [songA.uri]);
    await server.waitFor((m) => m.type === 'state' && m.liked === false, { since, what: 'unliked state' });

    since = server.mark();
    fake.advance(); // B starts; the display still shows A for a moment
    await server.waitFor((m) => m.type === 'state' && m.uri === songB.uri, { since, what: 'state for B' });
    since = server.mark();
    result = await server.command('like', { uri: songA.uri });
    assert.equal(result.ok, true);
    assert.deepEqual(fake.calls('add').at(-1).args, [songA.uri], 'likes A, not the playing B');
    assert.ok(fake.liked.has(songA.uri));
    await sleep(150);
    assert.equal(server.messages('state', since).length, 0, 'B did not change');

    const adds = fake.calls('add').length;
    for (const [action, fields, error] of [
      ['like', { uri: ep.uri }, 'not_likeable'],
      ['unlike', { uri: 'spotify:local:Artist:Album:Title:200' }, 'not_likeable'],
      ['like', { uri: 'spotify:playlist:37i9dQZF1DXcBWIGoYBM5M' }, 'not_likeable'],
      ['like', {}, 'bad_request'],
    ]) {
      result = await server.command(action, fields);
      assert.deepEqual({ ok: result.ok, error: result.error }, { ok: false, error }, `${action} ${JSON.stringify(fields)}`);
    }
    assert.equal(fake.calls('add').length, adds);
    assert.equal(fake.calls('remove').length, 1);

    since = server.mark();
    fake.failNext('remove', new Error('network down'));
    result = await server.command('unlike', { uri: songB.uri });
    assert.deepEqual({ ok: result.ok, error: result.error }, { ok: false, error: 'network down' });
    await waitUntil(() => {
      const states = server.messages('state', since);
      return states.some((m) => m.liked === false) && states.at(-1).liked === true;
    }, { what: 'the heart to empty, then come back after the failed unlike' });
    assertClean(env);
  });

  test('play_queue_item plays exactly the tapped row, or refuses', async (t) => {
    const env = await setup(t);
    const { fake, server } = env;
    const { songA, songC } = env.songs;
    await synced(env);

    let since = server.mark();
    let result = await server.command('play_queue_item', { itemUri: songC.uri, uid: songC.uid, index: 2 });
    assert.equal(result.ok, true);
    assert.deepEqual(fake.calls('skipToNext').at(-1).args, [{ uri: songC.uri, uid: songC.uid }]);
    await server.waitFor((m) => m.type === 'state' && m.uri === songC.uri, { since, what: 'state for C' });

    const rows = ['E', 'F', 'G'].map((name) => track({ id: tid(`Song${name}`), title: `Song ${name}` }));
    since = server.mark();
    fake.setQueue(rows);
    await server.waitFor((m) => m.type === 'queue' && m.total === 3, { since, what: 'new queue' });
    since = server.mark();
    result = await server.command('play_queue_item', { itemUri: rows[1].uri, uid: 'stale-uid', index: 1 });
    assert.equal(result.ok, true, 'a stale uid falls back to the row with the same song');
    assert.deepEqual(fake.calls('skipToNext').at(-1).args, [{ uri: rows[1].uri, uid: rows[1].uid }]);
    await server.waitFor((m) => m.type === 'state' && m.uri === rows[1].uri, { since, what: 'state for F' });

    const skips = fake.calls('skipToNext').length;
    result = await server.command('play_queue_item', { itemUri: songA.uri, uid: songA.uid, index: 0 });
    assert.deepEqual({ ok: result.ok, error: result.error }, { ok: false, error: 'not_in_queue' });
    result = await server.command('play_queue_item', { uid: 'x', index: 0 });
    assert.deepEqual({ ok: result.ok, error: result.error }, { ok: false, error: 'bad_request' });
    assert.equal(fake.calls('skipToNext').length, skips, 'Spotify was not asked to skip');
    assert.equal(fake.state.item.uri, rows[1].uri, 'still playing F');
    assertClean(env);
  });

  test('unknown actions, Spotify errors, missing ids, request_state and junk messages', async (t) => {
    const env = await setup(t);
    const { fake, server } = env;
    await synced(env);

    let result = await server.command('dance');
    assert.deepEqual({ ok: result.ok, error: result.error }, { ok: false, error: 'unknown_action' });

    fake.failNext('skipToNext');
    result = await server.command('next');
    assert.equal(result.ok, false);
    assert.match(result.error, /Command failed with code 'FORBIDDEN'/);

    let since = server.mark();
    server.sendJson({ type: 'command', action: 'play_pause' });
    const anonymous = await server.waitFor((m) => m.type === 'result', { since, what: 'result without id' });
    assert.deepEqual(anonymous, { type: 'result', id: null, ok: true, error: '' });

    since = server.mark();
    server.sendJson({ type: 'request_state' });
    await server.waitFor((m) => m.type === 'state', { since, what: 'state on request' });
    await server.waitFor((m) => m.type === 'queue', { since, what: 'queue on request' });

    const peer = server.authedPeer();
    peer.write(0x1, Buffer.from('{not json'));
    peer.write(0x2, Buffer.from([1, 2, 3]));
    peer.sendJson([1, 2, 3]);
    peer.sendJson({ type: 'command' });
    peer.write(0x1, Buffer.from(JSON.stringify({ type: 'request_state', pad: 'x'.repeat(70000) })));
    await sleep(200);
    result = await server.command('play_pause');
    assert.equal(result.ok, true, 'still answering');
    assertClean(env);
  });
});

describe('lyrics', () => {
  // A stand-in for LRCLIB: answers by track name, records every request.
  function lrclib(answers) {
    const requests = [];
    const fetch = async (url, init) => {
      requests.push({ url, init });
      const track = new URL(url).searchParams.get('track_name');
      const answer = answers[track] ?? { status: 404 };
      if (answer.throws) throw new Error('network');
      return {
        status: answer.status ?? 200,
        headers: { get: (name) => (answer.headers ?? {})[name.toLowerCase()] ?? null },
        json: async () => answer.body,
      };
    };
    return { fetch, requests };
  }

  test('Spotify\'s time-synced lyrics, cached per song', async (t) => {
    const web = lrclib({});
    const env = await setup(t, { fetch: web.fetch });
    const { fake, server } = env;
    const { songA } = env.songs;
    await synced(env);
    const id = songA.uri.split(':')[2];
    fake.setSpotifyLyrics(id, { lyrics: { syncType: 'LINE_SYNCED', lines: [
      { startTimeMs: '1000', words: 'First line' }, { startTimeMs: '4500', words: 'Second\u0007line' },
      { startTimeMs: '9000', words: '\u266a' },
    ] } });
    let since = server.mark();
    let result = await server.command('lyrics', { uri: songA.uri, title: 'Song A', artist: 'Artist 1', album: 'Album A', durationMs: 200000 });
    assert.equal(result.ok, true);
    const reply = await server.waitFor((m) => m.type === 'lyrics', { since, what: 'lyrics' });
    assert.deepEqual(reply, { type: 'lyrics', id: result.id, uri: songA.uri, source: 'spotify', synced: true, lines: [
      { text: 'First line', t: 1000 }, { text: 'Second line', t: 4500 }, { text: '\u266a', t: 9000 },
    ] });
    // The lyrics message comes before the result.
    const order = server.messages(null, since).map((m) => m.type);
    assert.ok(order.indexOf('lyrics') < order.indexOf('result'));
    assert.equal(fake.recorder.cosmos.length, 1);
    assert.match(fake.recorder.cosmos[0], /^https:\/\/spclient\.wg\.spotify\.com\/color-lyrics\/v2\/track\/SongA0+\?format=json&vocalRemoval=false&market=from_token$/);
    // Asked again: from the cache, nobody is asked.
    since = server.mark();
    result = await server.command('lyrics', { uri: songA.uri, title: 'Song A', artist: 'Artist 1' });
    const again = await server.waitFor((m) => m.type === 'lyrics', { since, what: 'cached lyrics' });
    assert.equal(again.lines.length, 3);
    assert.equal(fake.recorder.cosmos.length, 1);
    assert.equal(web.requests.length, 0);
    assertClean(env);
  });

  test('unsynced Spotify lyrics, then LRCLIB when Spotify has none, then none', async (t) => {
    const web = lrclib({
      'Song B': { body: { syncedLyrics: '[00:01.50] One\n[00:03.25][00:20.00]Chorus\n[ar: tag]\nplain', plainLyrics: 'One\nChorus' } },
      'Song C': { body: { syncedLyrics: null, plainLyrics: 'Verse one\n\nVerse two' } },
      'Song D': { body: { instrumental: true } },
    });
    const env = await setup(t, { fetch: web.fetch });
    const { fake, server } = env;
    const { songA, songB, songC, songD } = env.songs;
    await synced(env);
    fake.setSpotifyLyrics(songA.uri.split(':')[2], { lyrics: { syncType: 'UNSYNCED', lines: [{ startTimeMs: '0', words: 'Plain' }] } });
    const ask = async (song, title) => {
      const since = server.mark();
      const result = await server.command('lyrics', { uri: song.uri, title, artist: 'Artist', album: 'Album', durationMs: 180400 });
      assert.equal(result.ok, true);
      return server.waitFor((m) => m.type === 'lyrics' && m.id === result.id, { since, what: 'lyrics of ' + title });
    };
    let reply = await ask(songA, 'Song A');
    assert.deepEqual([reply.source, reply.synced, reply.lines], ['spotify', false, [{ text: 'Plain' }]]);
    reply = await ask(songB, 'Song B');
    assert.deepEqual([reply.source, reply.synced], ['lrclib', true]);
    assert.deepEqual(reply.lines, [{ text: 'One', t: 1500 }, { text: 'Chorus', t: 3250 }, { text: 'Chorus', t: 20000 }]);
    const request = web.requests.at(-1);
    const url = new URL(request.url);
    assert.equal(url.origin + url.pathname, 'https://lrclib.net/api/get');
    assert.deepEqual(Object.fromEntries(url.searchParams), { artist_name: 'Artist', track_name: 'Song B', album_name: 'Album', duration: '180' });
    assert.deepEqual(JSON.parse(JSON.stringify(request.init.headers)), { 'x-user-agent': 'espdesktop-nowplaying/1.2.0' });
    assert.equal(request.init.credentials, 'omit');
    reply = await ask(songC, 'Song C');
    assert.deepEqual([reply.source, reply.synced, reply.lines.map((l) => l.text)], ['lrclib', false, ['Verse one', '', 'Verse two']]);
    reply = await ask(songD, 'Song D');
    assert.deepEqual([reply.source, reply.lines], ['none', []]);
    assert.equal(web.requests.length, 3, 'one LRCLIB request per song');
    // Every Spotify request went to the lyrics endpoint only.
    assert.ok(fake.recorder.cosmos.every((u) => u.startsWith('https://spclient.wg.spotify.com/color-lyrics/v2/track/')));
    assertClean(env);
  });

  test('local files, podcasts, LRCLIB errors and 429, bad requests', async (t) => {
    const web = lrclib({
      Busy: { status: 429, headers: { 'retry-after': '120' } },
      Broken: { throws: true },
    });
    const env = await setup(t, { fetch: web.fetch });
    const { server } = env;
    await synced(env);
    const ask = async (fields) => {
      const since = server.mark();
      const result = await server.command('lyrics', fields);
      const reply = result.ok ? await server.waitFor((m) => m.type === 'lyrics' && m.id === result.id, { since }) : null;
      return { result, reply };
    };
    let { reply } = await ask({ uri: 'spotify:local:Artist:Album:Title:215', title: 'Title', artist: 'Artist' });
    assert.deepEqual([reply.source, reply.lines], ['none', []]);
    ({ reply } = await ask({ uri: 'spotify:episode:' + tid('Episode1'), title: 'Episode 1', artist: 'Show' }));
    assert.equal(reply.source, 'none');
    assert.equal(web.requests.length, 0, 'nobody is asked for local files or podcasts');
    // A network error: none now, and asked again next time (not cached).
    ({ reply } = await ask({ uri: 'spotify:track:' + tid('Broken'), title: 'Broken', artist: 'X' }));
    assert.equal(reply.source, 'none');
    ({ reply } = await ask({ uri: 'spotify:track:' + tid('Broken'), title: 'Broken', artist: 'X' }));
    assert.equal(web.requests.length, 2);
    // 429: LRCLIB is left alone for Retry-After seconds.
    ({ reply } = await ask({ uri: 'spotify:track:' + tid('Busy'), title: 'Busy', artist: 'X' }));
    assert.equal(reply.source, 'none');
    ({ reply } = await ask({ uri: 'spotify:track:' + tid('Other'), title: 'Other', artist: 'X' }));
    assert.equal(web.requests.length, 3, 'paused after the 429');
    const { result } = await ask({ title: 'No uri' });
    assert.deepEqual({ ok: result.ok, error: result.error }, { ok: false, error: 'bad_request' });
    assertClean(env);
  });

  test('a song with hundreds of long lines stays under the message limit', async (t) => {
    const env = await setup(t);
    const { fake, server } = env;
    const { songA } = env.songs;
    await synced(env);
    const lines = Array.from({ length: 900 }, (_, i) => ({ startTimeMs: String(i * 1000), words: '"\\'.repeat(200) }));
    fake.setSpotifyLyrics(songA.uri.split(':')[2], { lyrics: { syncType: 'LINE_SYNCED', lines } });
    const since = server.mark();
    const result = await server.command('lyrics', { uri: songA.uri, title: 'Song A', artist: 'Artist 1' });
    assert.equal(result.ok, true);
    const reply = await server.waitFor((m) => m.type === 'lyrics', { since });
    assert.ok(reply.lines.length > 50 && reply.lines.length <= 600, String(reply.lines.length));
    assert.ok(JSON.stringify(reply).length <= 60000);
    assert.ok(reply.lines.every((line) => line.text.length <= 300));
    assertClean(env);
  });
});
