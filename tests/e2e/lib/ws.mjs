// A raw WebSocket client for tests that need to send what a browser never would:
// unmasked or fragmented frames, bad close codes, invalid UTF-8. Well-behaved tests
// use Node's built-in WebSocket instead.
import net from 'node:net';
import crypto from 'node:crypto';

export const OP = { CONT: 0, TEXT: 1, BINARY: 2, CLOSE: 8, PING: 9, PONG: 10 };

// encodes one client frame; `mask: false` makes an invalid one
export function frame(opcode, payload = Buffer.alloc(0), { fin = true, mask = true } = {}) {
  const data = Buffer.isBuffer(payload) ? payload : Buffer.from(payload);
  const len = data.length;
  const head = [(fin ? 0x80 : 0) | opcode];
  if (len < 126) head.push((mask ? 0x80 : 0) | len);
  else if (len <= 0xffff) head.push((mask ? 0x80 : 0) | 126, len >> 8, len & 0xff);
  else {
    head.push((mask ? 0x80 : 0) | 127, 0, 0, 0, 0);
    head.push((len >>> 24) & 0xff, (len >>> 16) & 0xff, (len >>> 8) & 0xff, len & 0xff);
  }
  if (!mask) return Buffer.concat([Buffer.from(head), data]);
  const key = crypto.randomBytes(4);
  const masked = Buffer.alloc(len);
  for (let i = 0; i < len; i++) masked[i] = data[i] ^ key[i & 3];
  return Buffer.concat([Buffer.from(head), key, masked]);
}

export function closePayload(code, reason = '') {
  const b = Buffer.alloc(2);
  b.writeUInt16BE(code);
  return Buffer.concat([b, Buffer.from(reason)]);
}

// Opens a socket with the handshake done. Returns { response, send(buf), next(timeoutMs),
// closed, end() }: next() resolves to the next server frame { opcode, fin, payload, code?,
// reason? }, or null once the server has closed the TCP connection.
export function connect(baseUrl, path, { key = crypto.randomBytes(16).toString('base64'), headers = {} } = {}) {
  const { hostname, port } = new URL(baseUrl);
  return new Promise((resolve, reject) => {
    const socket = net.connect({ host: hostname, port: Number(port) });
    let buf = Buffer.alloc(0);
    let handshake = null;
    const frames = [];
    const waiters = [];
    let ended = false;
    let resolveClosed;
    const closed = new Promise((r) => { resolveClosed = r; });

    function pump() {
      while (true) {
        if (buf.length < 2) break;
        const fin = (buf[0] & 0x80) !== 0;
        const opcode = buf[0] & 0x0f;
        let len = buf[1] & 0x7f;
        let off = 2;
        if (len === 126) { if (buf.length < 4) break; len = buf.readUInt16BE(2); off = 4; }
        else if (len === 127) { if (buf.length < 10) break; len = Number(buf.readBigUInt64BE(2)); off = 10; }
        if (buf.length < off + len) break;
        const payload = buf.subarray(off, off + len);
        buf = buf.subarray(off + len);
        const f = { opcode, fin, payload };
        if (opcode === OP.CLOSE) {
          f.code = payload.length >= 2 ? payload.readUInt16BE(0) : 1005;
          f.reason = payload.subarray(2).toString('utf8');
        }
        frames.push(f);
      }
      while (waiters.length && (frames.length || ended)) {
        waiters.shift()(frames.length ? frames.shift() : null);
      }
    }

    socket.on('connect', () => {
      const lines = [
        `GET ${path} HTTP/1.1`, `Host: ${hostname}:${port}`, 'Upgrade: websocket', 'Connection: Upgrade',
        `Sec-WebSocket-Key: ${key}`, 'Sec-WebSocket-Version: 13',
        ...Object.entries(headers).map(([k, v]) => `${k}: ${v}`), '', '',
      ];
      socket.write(lines.join('\r\n'));
    });
    socket.on('data', (d) => {
      buf = Buffer.concat([buf, d]);
      if (handshake === null) {
        const end = buf.indexOf('\r\n\r\n');
        if (end < 0) return;
        const text = buf.subarray(0, end).toString('latin1');
        buf = buf.subarray(end + 4);
        const [statusLine, ...rest] = text.split('\r\n');
        const hs = {};
        for (const line of rest) {
          const i = line.indexOf(':');
          hs[line.slice(0, i).toLowerCase()] = line.slice(i + 1).trim();
        }
        handshake = { status: Number(statusLine.split(' ')[1]), headers: hs, statusLine };
        resolve({
          response: handshake,
          send: (b) => socket.write(b),
          next: (timeoutMs = 3000) => new Promise((res, rej) => {
            const t = setTimeout(() => rej(new Error(`no frame within ${timeoutMs} ms`)), timeoutMs);
            waiters.push((f) => { clearTimeout(t); res(f); });
            pump();
          }),
          closed,
          end: () => socket.destroy(),
          rest: () => buf,
        });
      }
      pump();
    });
    const finish = () => {
      if (ended) return;
      ended = true;
      resolveClosed();
      if (handshake === null) reject(new Error('connection closed before the handshake'));
      pump();
    };
    socket.on('end', finish);
    socket.on('close', finish);
    socket.on('error', (err) => { if (handshake === null) reject(err); finish(); });
  });
}

// a WebSocket from Node's built-in client, open; rejects if it doesn't open
export function open(baseUrl, path) {
  const url = baseUrl.replace(/^http/, 'ws') + path;
  return new Promise((resolve, reject) => {
    const ws = new WebSocket(url);
    ws.binaryType = 'arraybuffer';
    const messages = [];
    const waiters = [];
    ws.addEventListener('message', (e) => {
      if (waiters.length) waiters.shift()(e.data);
      else messages.push(e.data);
    });
    ws.next = (timeoutMs = 3000) => new Promise((res, rej) => {
      if (messages.length) return res(messages.shift());
      const t = setTimeout(() => rej(new Error(`no message within ${timeoutMs} ms`)), timeoutMs);
      waiters.push((d) => { clearTimeout(t); res(d); });
    });
    ws.closedEvent = new Promise((res) => ws.addEventListener('close', res));
    ws.addEventListener('open', () => resolve(ws), { once: true });
    ws.addEventListener('error', (e) => reject(new Error(`WebSocket error: ${e.message || 'failed'}`)), { once: true });
  });
}
