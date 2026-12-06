// A stand-in for the companion's side of the local link, as specified:
// ws://127.0.0.1:<port>/spotify, Origin must be https://xpui.app.spotify.com,
// at most 2 peers, the first message must be hello{token} within 5 s, the
// token is compared in constant time, then {"type":"welcome","version":1} or
// a close with code 4001. Pings every pingMs. Plain RFC 6455 on node:http,
// no dependencies.

import { EventEmitter } from 'node:events';
import { createHash, timingSafeEqual } from 'node:crypto';
import http from 'node:http';

export const SPOTIFY_ORIGIN = 'https://xpui.app.spotify.com';
const GUID = '258EAFA5-E914-47DA-95CA-C5AB0DC85B11';
const MAX_MESSAGE = 65536;

function frame(opcode, payload = Buffer.alloc(0)) {
  const length = payload.length;
  let header;
  if (length < 126) {
    header = Buffer.from([0x80 | opcode, length]);
  } else if (length < 65536) {
    header = Buffer.alloc(4);
    header[0] = 0x80 | opcode;
    header[1] = 126;
    header.writeUInt16BE(length, 2);
  } else {
    header = Buffer.alloc(10);
    header[0] = 0x80 | opcode;
    header[1] = 127;
    header.writeBigUInt64BE(BigInt(length), 2);
  }
  return Buffer.concat([header, payload]); // server frames are not masked
}

function closePayload(code, reason = '') {
  const body = Buffer.alloc(2 + Buffer.byteLength(reason));
  body.writeUInt16BE(code, 0);
  body.write(reason, 2);
  return body;
}

function sameToken(given, expected) {
  const a = Buffer.from(String(given ?? ''));
  const b = Buffer.from(String(expected));
  return a.length === b.length && timingSafeEqual(a, b);
}

class Peer {
  constructor(stub, socket, id) {
    this.stub = stub;
    this.socket = socket;
    this.id = id;
    this.buffer = Buffer.alloc(0);
    this.fragments = [];
    this.authed = false;
    this.closed = false;
    this.pongs = 0;
    this.helloTimer = setTimeout(() => this.close(4002, 'no hello'), stub.helloTimeoutMs);
    this.pingTimer = setInterval(() => this.write(0x9, Buffer.from('ping')), stub.pingMs);
    socket.on('data', (chunk) => this.onData(chunk));
    socket.on('close', () => this.onClosed());
    socket.on('error', () => {});
  }

  write(opcode, payload) {
    if (this.closed || this.socket.destroyed) return;
    this.socket.write(frame(opcode, payload));
  }

  sendJson(message) {
    this.write(0x1, Buffer.from(JSON.stringify(message)));
  }

  close(code = 1000, reason = '') {
    if (this.closed) return;
    this.write(0x8, closePayload(code, reason));
    this.closed = true;
    this.socket.end();
    setTimeout(() => this.socket.destroy(), 200).unref();
  }

  onData(chunk) {
    this.buffer = Buffer.concat([this.buffer, chunk]);
    while (this.buffer.length >= 2) {
      const first = this.buffer[0];
      const second = this.buffer[1];
      const fin = (first & 0x80) !== 0;
      const opcode = first & 0x0f;
      const masked = (second & 0x80) !== 0;
      let length = second & 0x7f;
      let offset = 2;
      if (length === 126) {
        if (this.buffer.length < 4) return;
        length = this.buffer.readUInt16BE(2);
        offset = 4;
      } else if (length === 127) {
        if (this.buffer.length < 10) return;
        length = Number(this.buffer.readBigUInt64BE(2));
        offset = 10;
      }
      if (!masked || length > MAX_MESSAGE) {
        this.close(1002, 'protocol error');
        return;
      }
      if (this.buffer.length < offset + 4 + length) return;
      const mask = this.buffer.subarray(offset, offset + 4);
      const payload = Buffer.from(this.buffer.subarray(offset + 4, offset + 4 + length));
      for (let i = 0; i < payload.length; i += 1) payload[i] ^= mask[i % 4];
      this.buffer = this.buffer.subarray(offset + 4 + length);
      if (opcode === 0x8) {
        this.close(payload.length >= 2 ? payload.readUInt16BE(0) : 1000);
        return;
      }
      if (opcode === 0x9) {
        this.write(0xa, payload);
        continue;
      }
      if (opcode === 0xa) {
        this.pongs += 1;
        this.stub.pongs += 1;
        continue;
      }
      if (opcode === 0x1 || opcode === 0x0) {
        this.fragments.push(payload);
        if (!fin) continue;
        const text = Buffer.concat(this.fragments).toString('utf8');
        this.fragments = [];
        this.onText(text);
        continue;
      }
      this.close(1003, 'unsupported');
      return;
    }
  }

  onText(text) {
    let message;
    try {
      message = JSON.parse(text);
    } catch {
      this.close(1007, 'bad json');
      return;
    }
    const entry = { peer: this.id, message, at: Date.now() };
    this.stub.received.push(entry);
    this.stub.emit('message', entry);
    if (this.authed) return;
    clearTimeout(this.helloTimer);
    if (message?.type !== 'hello' || !sameToken(message.token, this.stub.token)) {
      this.stub.rejected += 1;
      this.close(4001, 'bad token');
      return;
    }
    this.authed = true;
    this.stub.emit('auth', this);
    if (this.stub.welcome) this.sendJson({ type: 'welcome', version: 1 });
  }

  onClosed() {
    this.closed = true;
    clearTimeout(this.helloTimer);
    clearInterval(this.pingTimer);
    this.stub.peers.delete(this);
    this.stub.emit('close', this);
  }
}

export class CompanionStub extends EventEmitter {
  constructor({ token, origin = SPOTIFY_ORIGIN, pingMs = 20000, helloTimeoutMs = 5000, maxPeers = 2, welcome = true } = {}) {
    super();
    this.token = token;
    this.origin = origin;
    this.pingMs = pingMs;
    this.helloTimeoutMs = helloTimeoutMs;
    this.maxPeers = maxPeers;
    this.welcome = welcome;
    this.peers = new Set();
    this.received = [];
    this.handshakes = [];
    this.connections = 0;
    this.rejected = 0;
    this.pongs = 0;
    this.nextCommandId = 0;
    this.server = null;
    this.port = 0;
  }

  start(port = this.port) {
    return new Promise((resolve, reject) => {
      const server = http.createServer((req, res) => {
        res.writeHead(426, { Connection: 'close' });
        res.end();
      });
      server.on('upgrade', (req, socket) => this.onUpgrade(req, socket));
      server.once('error', reject);
      server.listen(port, '127.0.0.1', () => {
        this.server = server;
        this.port = server.address().port;
        resolve(this.port);
      });
    });
  }

  onUpgrade(req, socket) {
    const headers = req.headers;
    this.handshakes.push({ url: req.url, origin: headers.origin, host: headers.host });
    const refuse = (status, text) => {
      socket.end(`HTTP/1.1 ${status} ${text}\r\nContent-Length: 0\r\nConnection: close\r\n\r\n`);
    };
    if (req.url !== '/spotify') return refuse(404, 'Not Found');
    if (headers.origin !== this.origin) return refuse(403, 'Forbidden');
    if ((headers.upgrade ?? '').toLowerCase() !== 'websocket' || headers['sec-websocket-version'] !== '13' || !headers['sec-websocket-key']) {
      return refuse(400, 'Bad Request');
    }
    if (this.peers.size >= this.maxPeers) return refuse(503, 'Service Unavailable');
    const accept = createHash('sha1').update(headers['sec-websocket-key'] + GUID).digest('base64');
    socket.write('HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n'
      + `Sec-WebSocket-Accept: ${accept}\r\n\r\n`);
    socket.setNoDelay(true);
    this.connections += 1;
    const peer = new Peer(this, socket, this.connections);
    this.peers.add(peer);
    this.emit('connection', peer);
  }

  // Close every peer (with a close frame, or abruptly) and stop listening.
  async stop({ code = 1001, abrupt = false } = {}) {
    for (const peer of [...this.peers]) {
      if (abrupt) peer.socket.destroy();
      else peer.close(code, 'companion stopping');
    }
    const server = this.server;
    this.server = null;
    if (!server) return;
    await new Promise((resolve) => {
      server.close(() => resolve());
      server.closeAllConnections?.();
    });
    for (const peer of [...this.peers]) peer.socket.destroy();
  }

  authedPeer() {
    return [...this.peers].reverse().find((peer) => peer.authed && !peer.closed) ?? null;
  }

  sendJson(message) {
    const peer = this.authedPeer();
    if (!peer) throw new Error('no authenticated peer');
    peer.sendJson(message);
  }

  mark() {
    return this.received.length;
  }

  messages(type, since = 0) {
    return this.received.slice(since).map((entry) => entry.message).filter((message) => !type || message.type === type);
  }

  waitFor(predicate, { since = 0, timeoutMs = 3000, what = 'message' } = {}) {
    const found = this.received.slice(since).find((entry) => predicate(entry.message, entry));
    if (found) return Promise.resolve(found.message);
    return new Promise((resolve, reject) => {
      const timer = setTimeout(() => {
        this.off('message', onMessage);
        reject(new Error(`timed out after ${timeoutMs} ms waiting for ${what}`));
      }, timeoutMs);
      const onMessage = (entry) => {
        if (this.received.indexOf(entry) < since || !predicate(entry.message, entry)) return;
        clearTimeout(timer);
        this.off('message', onMessage);
        resolve(entry.message);
      };
      this.on('message', onMessage);
    });
  }

  // Send a command as the companion would and wait for its result.
  async command(action, fields = {}, { timeoutMs = 3000 } = {}) {
    this.nextCommandId += 1;
    const id = this.nextCommandId;
    const since = this.mark();
    this.sendJson({ type: 'command', id, action, ...fields });
    return this.waitFor((m) => m.type === 'result' && m.id === id, { since, timeoutMs, what: `result of ${action} #${id}` });
  }
}
