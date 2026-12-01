// connect() from 'cloudflare:sockets': plain TCP to a server this test runs.
import { describe, it, before, after } from 'node:test';
import assert from 'node:assert/strict';
import net from 'node:net';

import { startServer, isRemote } from './lib/target.mjs';
import { request } from './lib/http.mjs';

// an address of this machine the server under test can reach: on a board, the network
// decides (the route this machine takes to the board may be one the board can't take back)
const host = process.env.ISERE_TEST_HOST || (isRemote ? null : '127.0.0.1');

describe('outbound sockets', { skip: host === null && 'set ISERE_TEST_HOST to an address of this machine the board can reach' }, () => {
  let server, peer, port;
  let leftOpen = null;        // the connection that got 'left open', and whether it closed
  let mode = 'echo';

  before(async () => {
    server = await startServer();
    peer = net.createServer((c) => {
      const conn = { closed: false };
      c.on('data', (d) => { if (d.toString().includes('left open')) leftOpen = conn; });
      c.on('close', () => { conn.closed = true; });
      c.on('error', () => {});
      if (mode === 'peer-close') { c.end('bye'); return; }
      c.pipe(c);
    });
    await new Promise((resolve) => peer.listen(0, isRemote ? '0.0.0.0' : '127.0.0.1', resolve));
    port = peer.address().port;
  });
  after(async () => {
    await new Promise((resolve) => peer.close(resolve));
    await server.stop();
  });

  async function socket(m, extra = '') {
    mode = m;
    const res = await request(server.url, `/__test/socket?mode=${m}&host=${host}&port=${port}${extra}`, { timeoutMs: 15000 });
    assert.equal(res.status, 200, res.body);
    return JSON.parse(res.body);
  }

  it('is the same connect() from cloudflare:sockets and isere:sockets', async () => {
    assert.equal((await socket('same')).result, true);
  });

  it('writes, then reads the echo back, with the write queued until the socket opens', async () => {
    assert.equal((await socket('echo')).result, 'hello');
    assert.equal((await socket('string')).result, 'hello', '"host:port" works too');
  });

  it('moves more than a read or a write takes at once, in order', async () => {
    const n = isRemote ? 12000 : 200000;
    const got = (await socket('big', `&n=${n}`)).result;
    assert.equal(got.total, n);
    assert.equal(got.ok, true);
    assert.ok(got.reads > 1, 'came in more than one read');
  });

  it('ends reading when the peer closes, and resolves closed', async () => {
    assert.deepEqual((await socket('peer-close')).result, { got: 'bye', done: true });
  });

  it('rejects opened when the connection is refused', async () => {
    const closed = net.createServer();
    await new Promise((resolve) => closed.listen(0, isRemote ? '0.0.0.0' : '127.0.0.1', resolve));
    const deadPort = closed.address().port;
    await new Promise((resolve) => closed.close(resolve));
    const res = await request(server.url, `/__test/socket?mode=refused&host=${host}&port=${deadPort}`, { timeoutMs: 15000 });
    const got = JSON.parse(res.body).result;
    assert.equal(got.error, 'SocketError');
    assert.match(got.message, /refused|failed/);
  });

  it('fails a write after close', async () => {
    assert.deepEqual((await socket('close-then-write')).result, { error: 'SocketError' });
  });

  it('closes a socket the handler leaves open once the response is out', async () => {
    leftOpen = null;
    assert.equal((await socket('leave-open')).result, 'responded');
    for (let i = 0; i < 50 && !(leftOpen && leftOpen.closed); i++) await new Promise((r) => setTimeout(r, 20));
    assert.ok(leftOpen, 'the peer got what the handler wrote');
    assert.equal(leftOpen.closed, true, 'and then the connection closed');
  });

  it('refuses a socket past the limit, and the request still answers', async () => {
    const got = (await socket('limit')).result;
    assert.ok(got.opened >= 1 && got.opened < 64, JSON.stringify(got));
    assert.equal(got.error, 'TypeError');
    assert.match(got.message, /too many open sockets/);
    assert.equal((await socket('echo')).result, 'hello', 'the closed ones were freed');
  });
});
