// WebSockets: a handler answers an upgrade with `new Response(null, { status: 101,
// webSocket })` from a WebSocketPair, and the connection carries RFC 6455 frames from
// then on. A misbehaving client or listener loses its own socket, never the server.
import { describe, it, before, after } from 'node:test';
import assert from 'node:assert/strict';
import { setTimeout as sleep } from 'node:timers/promises';

import { startServer, metrics, isRemote } from './lib/target.mjs';
import { request } from './lib/http.mjs';
import { connect, frame, closePayload, open, OP } from './lib/ws.mjs';

const WS = '/__test/ws';

async function closes(url) {
  return JSON.parse((await request(url, `${WS}?mode=closes`)).body);
}

describe('websockets', () => {
  let server;
  before(async () => { server = await startServer(); });
  after(async () => { await server.stop(); });

  it('answers the handshake with the RFC 6455 accept key', async () => {
    // the example key and answer from RFC 6455 section 1.3
    const c = await connect(server.url, WS, { key: 'dGhlIHNhbXBsZSBub25jZQ==' });
    assert.equal(c.response.status, 101);
    assert.equal(c.response.headers.upgrade, 'websocket');
    assert.equal(c.response.headers.connection, 'Upgrade');
    assert.equal(c.response.headers['sec-websocket-accept'], 's3pPLMBiTxaQ9kYGzzhZRbK+xOo=');
    assert.equal(c.response.headers['x-socket'], 'yes');
    assert.equal(c.response.headers['content-length'], undefined);
    c.end();
  });

  it('echoes text and binary messages', async () => {
    const ws = await open(server.url, WS);
    ws.send('hello, isère');
    assert.equal(await ws.next(), 'hello, isère');
    const bytes = new Uint8Array([0, 1, 2, 250, 255]);
    ws.send(bytes);
    assert.deepEqual(new Uint8Array(await ws.next()), bytes);
    // a message over 64 KB on the wire and one using the 16-bit length
    ws.send('big:10000');
    assert.equal((await ws.next()).length, 10000);
    ws.close();
    await ws.closedEvent;
  });

  it('sends what the handler sent before its Response went out', async () => {
    const ws = await open(server.url, `${WS}?mode=greet`);
    assert.equal(await ws.next(), 'hello');
    ws.close();
  });

  it('closes from the server with its code and reason', async () => {
    const ws = await open(server.url, WS);
    ws.send('close');
    const ev = await ws.closedEvent;
    assert.equal(ev.code, 4000);
    assert.equal(ev.reason, 'bye');
  });

  it('closes before the 101 has gone out when the handler says so', async () => {
    const ws = await open(server.url, `${WS}?mode=close`);
    const ev = await ws.closedEvent;
    assert.equal(ev.code, 4001);
    assert.equal(ev.reason, 'not today');
  });

  it('tells the handler when the client closes, with its code', async () => {
    const ws = await open(server.url, WS);
    ws.close(3456, 'client leaving');
    await ws.closedEvent;
    await sleep(100);
    const seen = await closes(server.url);
    assert.ok(seen.some((c) => c.code === 3456 && c.reason === 'client leaving' && c.wasClean), JSON.stringify(seen));
  });

  it('tells the handler when the TCP connection just drops', async () => {
    const c = await connect(server.url, WS);
    c.end();
    await sleep(200);
    const seen = await closes(server.url);
    assert.ok(seen.some((x) => x.code === 1006 && !x.wasClean), JSON.stringify(seen));
  });

  it('puts fragmented messages back together and answers pings', async () => {
    const c = await connect(server.url, WS);
    c.send(Buffer.concat([
      frame(OP.TEXT, 'frag', { fin: false }),
      frame(OP.PING, 'are you there'),   // control frames may come between fragments
      frame(OP.CONT, 'men', { fin: false }),
      frame(OP.CONT, 'ted', { fin: true }),
    ]));
    const pong = await c.next();
    assert.equal(pong.opcode, OP.PONG);
    assert.equal(pong.payload.toString(), 'are you there');
    const msg = await c.next();
    assert.equal(msg.opcode, OP.TEXT);
    assert.equal(msg.payload.toString(), 'fragmented');
    c.send(frame(OP.CLOSE, closePayload(1000)));
    const close = await c.next();
    assert.equal(close.opcode, OP.CLOSE);
    assert.equal(close.code, 1000);
    assert.equal(await c.next(), null, 'the server hangs up after the closing handshake');
  });

  it('closes with 1002 on an unmasked frame or a bad close code', async () => {
    for (const bad of [frame(OP.TEXT, 'x', { mask: false }), frame(OP.CLOSE, closePayload(1005)),
      frame(OP.CONT, 'no message to continue'), frame(0x3, 'reserved opcode')]) {
      const c = await connect(server.url, WS);
      c.send(bad);
      const f = await c.next();
      assert.equal(f.opcode, OP.CLOSE);
      assert.equal(f.code, 1002);
      assert.equal(await c.next(), null);
    }
  });

  it('closes with 1007 on invalid UTF-8 text and 1009 on a message over the limit', async () => {
    let c = await connect(server.url, WS);
    c.send(frame(OP.TEXT, Buffer.from([0x68, 0xc3, 0x28])));
    assert.equal((await c.next()).code, 1007);
    c.end();

    c = await connect(server.url, WS);
    c.send(frame(OP.BINARY, Buffer.alloc(16 * 1024 + 1)));
    assert.equal((await c.next()).code, 1009);
    c.end();
  });

  it('answers 426 to a plain request for a socket, and plain responses to upgrades', async () => {
    const res = await request(server.url, WS);
    assert.equal(res.status, 426);
    assert.equal(res.headers.upgrade, 'websocket');
    assert.equal(res.headers['sec-websocket-version'], '13');

    const c = await connect(server.url, `${WS}?mode=plain`);
    assert.equal(c.response.status, 200);
    c.end();
  });

  it('keeps a socket open past the HTTP idle timeout', async () => {
    const ws = await open(server.url, WS);
    await sleep(6000);
    ws.send('still open?');
    assert.equal(await ws.next(), 'still open?');
    ws.close();
  });

  it('keeps the socket when a listener throws, and the other listeners run', async () => {
    const ws = await open(server.url, WS);
    ws.send('throw');
    assert.equal(await ws.next(), 'still here');
    ws.send('after');
    assert.equal(await ws.next(), 'after');
    ws.close();
  });

  it('closes a socket whose listener runs away with 1011, and nothing else', async () => {
    const other = await open(server.url, WS);
    const ws = await open(server.url, WS);
    ws.send('spin');
    const ev = await ws.closedEvent;
    assert.equal(ev.code, 1011);
    assert.equal((await request(server.url, '/')).status, 200);
    other.send('fine');
    assert.equal(await other.next(), 'fine');
    other.close();
    const m = await metrics(server.url);
    assert.ok(m.websockets.handler_timeouts >= 1);
  });

  it('closes every socket with 1011 when JerryScript runs out of heap, then carries on', async (t) => {
    if (server.version.runtime !== 'jerryscript') {
      t.skip('only JerryScript loses its instance when out of memory');
      return;
    }
    const other = await open(server.url, WS);
    const ws = await open(server.url, WS);
    ws.send('oom');
    const [a, b] = await Promise.all([ws.closedEvent, other.closedEvent]);
    assert.equal(a.code, 1011);
    assert.equal(b.code, 1011);
    assert.equal((await request(server.url, '/')).status, 200);
    const again = await open(server.url, WS);
    again.send('back');
    assert.equal(await again.next(), 'back');
    again.close();
    assert.ok((await metrics(server.url)).js.restarts >= 1);
  });

  it('counts sockets and messages at /__metrics', async () => {
    const before = (await metrics(server.url)).websockets;
    const ws = await open(server.url, WS);
    ws.send('one');
    await ws.next();
    const during = (await metrics(server.url)).websockets;
    assert.equal(during.open, before.open + 1);
    assert.equal(during.messages_in, before.messages_in + 1);
    assert.equal(during.messages_out, before.messages_out + 1);
    ws.close();
    await ws.closedEvent;
    await sleep(100);
    assert.equal((await metrics(server.url)).websockets.open, before.open);
  });
});

describe('websockets at the connection limit', { skip: isRemote && 'needs its own server' }, () => {
  let server;
  before(async () => {
    server = await startServer({ env: { ISERE_MAX_CONNECTIONS: '3', ISERE_WS_PING_MS: '500' } });
  });
  after(async () => { await server.stop(); });

  it('keeps one connection for HTTP and refuses sockets past that with 503', async () => {
    const a = await open(server.url, WS);
    const b = await open(server.url, WS);
    const c = await connect(server.url, WS);
    assert.equal(c.response.status, 503);
    c.end();
    assert.equal((await request(server.url, '/__version')).status, 200);
    assert.equal((await metrics(server.url)).websockets.refused, 1);
    a.close();
    b.close();
    await Promise.all([a.closedEvent, b.closedEvent]);
  });

  it('pings, and drops a client that never answers', async () => {
    // Node's client answers pings, so it stays
    const ws = await open(server.url, WS);
    const silent = await connect(server.url, WS);
    const ping = await silent.next(2000);
    assert.equal(ping.opcode, OP.PING);
    await silent.closed;
    ws.send('alive');
    assert.equal(await ws.next(), 'alive');
    ws.close();
  });
});
