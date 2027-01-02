// connect() from 'isere:sockets': plain TCP to a server this test runs.
import { describe, it, before, after } from 'node:test';
import assert from 'node:assert/strict';
import net from 'node:net';
import tls from 'node:tls';

import { startServer, isRemote } from './lib/target.mjs';
import { request } from './lib/http.mjs';
import { hasOpenssl } from './lib/jwt.mjs';
import { readTestCertificates, testCertificates } from './lib/tls.mjs';

// an address of this machine the server under test can reach: on a board, the network
// decides (the route this machine takes to the board may be one the board can't take back)
const host = process.env.ISERE_TEST_HOST || (isRemote ? null : '127.0.0.1');

describe('outbound sockets', { skip: host === null && 'set ISERE_TEST_HOST to an address of this machine the board can reach' }, () => {
  let server, peer, port;
  let leftOpen = null;        // the connection that got 'left open', and whether it closed
  let parkedPeer = null;      // the server's end of the last socket parked
  let mode = 'echo';

  before(async () => {
    server = await startServer();
    peer = net.createServer((c) => {
      const conn = { closed: false };
      c.on('data', (d) => {
        if (d.toString().includes('left open')) leftOpen = conn;
        if (d.toString().includes('park-me')) parkedPeer = c;
      });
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

  it('parks a socket in one request and unparks it in the next', async () => {
    assert.equal((await socket('park', '&key=k1')).result, 'park-me, then TypeError', 'the parked socket is no longer usable');
    assert.equal((await socket('unpark', '&key=k1')).result, 'again');
    assert.equal((await socket('unpark', '&key=k1')).result, null, 'once taken, it is gone');
    assert.equal((await socket('unpark', '&key=never-parked')).result, null);
  });

  it('closes a parked socket after its idle time', async () => {
    await socket('park', '&key=k2&idle=50');
    await new Promise((r) => setTimeout(r, 300));
    assert.equal((await socket('unpark', '&key=k2')).result, null);
  });

  it('closes a parked socket when the peer closes it', async () => {
    await socket('park', '&key=k3');
    parkedPeer.destroy();
    await new Promise((r) => setTimeout(r, 200));
    assert.equal((await socket('unpark', '&key=k3')).result, null);
  });

  it('refuses a socket past the limit, and the request still answers', async () => {
    const got = (await socket('limit')).result;
    assert.ok(got.opened >= 1 && got.opened < 64, JSON.stringify(got));
    assert.equal(got.error, 'TypeError');
    assert.match(got.message, /too many open sockets/);
    assert.equal((await socket('echo')).result, 'hello', 'the closed ones were freed');
  });
});

const tlsFixtureDir = process.env.ISERE_TEST_TLS_DIR;

describe('outbound sockets over TLS', {
  skip: (host === null && 'set ISERE_TEST_HOST to an address of this machine the board can reach') ||
    (isRemote && !tlsFixtureDir && 'set ISERE_TEST_TLS_DIR and embed its ca.pem in the test firmware') ||
    (!isRemote && !hasOpenssl() && 'needs the openssl CLI'),
}, () => {
  // on Linux, by name: the certificate is checked against it
  const tlsHost = isRemote ? host : 'localhost';
  const listenOn = isRemote ? '0.0.0.0' : '127.0.0.1';
  let server, echo, starttls;

  before(async () => {
    const certs = isRemote ? readTestCertificates(tlsFixtureDir) : testCertificates();
    server = await startServer({ env: { ISERE_CA_FILE: certs.ca } });
    // TLS from the first byte, echoing
    echo = tls.createServer({ key: certs.key, cert: certs.cert }, (c) => { c.on('error', () => {}); c.pipe(c); });
    // plain until the client sends STARTTLS, then TLS over the same connection, echoing
    starttls = net.createServer((c) => {
      c.on('error', () => {});
      c.once('data', (d) => {
        if (d.toString() !== 'STARTTLS\n') { c.destroy(); return; }
        c.write('OK\n');
        const t = new tls.TLSSocket(c, { isServer: true, key: certs.key, cert: certs.cert });
        t.on('error', () => {});
        t.pipe(t);
      });
    });
    await new Promise((resolve) => echo.listen(0, listenOn, resolve));
    await new Promise((resolve) => starttls.listen(0, listenOn, resolve));
  });
  after(async () => {
    await new Promise((resolve) => echo.close(resolve));
    await new Promise((resolve) => starttls.close(resolve));
    await server.stop();
  });

  async function socket(mode, port) {
    const res = await request(server.url, `/__test/socket?mode=${mode}&host=${tlsHost}&port=${port}`, { timeoutMs: 15000 });
    assert.equal(res.status, 200, res.body);
    return JSON.parse(res.body);
  }

  it('talks TLS from the start with secureTransport "on"', async () => {
    assert.equal((await socket('tls', echo.address().port)).result, 'hello');
  });

  it('upgrades a plain socket with startTls()', async () => {
    assert.deepEqual((await socket('starttls', starttls.address().port)).result, { ok: 'OK\n', got: 'hello' });
  });

  it("rejects opened when the certificate isn't for the expected host", async () => {
    const got = (await socket('starttls-wronghost', starttls.address().port)).result;
    assert.equal(got.ok, 'OK\n');
    assert.equal(got.error, 'SocketError');
    assert.match(got.message, /certificate verification failed/);
  });

  it('refuses startTls() without "starttls", and the old socket after it', async () => {
    assert.deepEqual((await socket('starttls-misuse', starttls.address().port)).result, {
      withoutOption: 'TypeError', oldWrite: 'TypeError', oldRead: 'TypeError', twice: 'TypeError',
    });
  });
});
