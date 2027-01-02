// Engine cleanup (criterion 10). The engine instance lives as long as the server, so
// whatever a request leaves behind (timers, promises, fetches, exceptions, crypto keys)
// would pile up in it. Each way a request can leave something behind gets its own
// test: run it many times and check that neither the JS heap nor the C heap grows.
// Runs on the board too. The last test frees the instance at shutdown (Linux only, since
// a board never shuts down) and checks nothing in it outlived its requests.
import { describe, it, before, after } from 'node:test';
import assert from 'node:assert/strict';
import { createServer } from 'node:http';

import { startServer, isRemote } from './lib/target.mjs';
import { request } from './lib/http.mjs';

// heap growth a request may cause before it counts as a leak: allocator bookkeeping
// moves a little, a leaked timer, promise or socket costs far more
const MAX_GROWTH_PER_REQUEST = 64;

describe('engine cleanup per request', () => {
  let server;
  before(async () => {
    // On Linux, shorten the timeout cases. A board uses its firmware deadline.
    server = await startServer({ env: { ISERE_HANDLER_TIMEOUT_MS: '500' } });
  });
  after(async () => { await server.stop(); });

  const heap = async () => {
    const m = JSON.parse((await request(server.url, '/__metrics?gc=1')).body);
    return { device: m.device.heap_in_use, engine: m.js.heap_used, restarts: m.js.restarts };
  };

  // runs `path` once to warm up (caches, lazily compiled prelude parts), then `times`
  // more, and checks the heaps after a collection didn't grow with them
  async function leavesNothing(path, { status = 200, times = 20, init = {} } = {}) {
    const p = typeof path === 'function' ? path : () => path;
    const send = async () => {
      const res = await request(server.url, p(), { timeoutMs: 15000, ...(typeof init === 'function' ? init() : init) });
      assert.equal(res.status, status, `${p()}: ${res.body}`);
    };
    await send();
    const before = await heap();
    for (let i = 0; i < times; i++) await send();
    // fetches and timers a request left running finish on their own; give them time
    await new Promise((r) => setTimeout(r, 200));
    const after = await heap();
    assert.equal(after.restarts, before.restarts, 'the engine instance was replaced');
    for (const kind of ['device', 'engine']) {
      const perRequest = (after[kind] - before[kind]) / times;
      assert.ok(perRequest < MAX_GROWTH_PER_REQUEST,
        `${p()}: ${kind} heap grew ${perRequest.toFixed(1)} bytes per request (${before[kind]} -> ${after[kind]})`);
    }
  }

  it('a plain request (prelude, polyfill globals, module)', () => leavesNothing('/'));
  it('a timer still pending at the response', () => leavesNothing('/__test/timers-pending'));
  it('a timer that fired', () => leavesNothing('/__test/timer-fires'));
  it('an interval cleared from its own callback', () => leavesNothing('/__test/interval'));
  it('a promise that never settles', () => leavesNothing('/__test/promise-pending'));
  it('an unhandled rejection', () => leavesNothing('/__test/rejection-unhandled'));
  it('a handler that throws', () => leavesNothing('/__test/throw', { status: 500 }));
  it('a handler that throws asynchronously', () => leavesNothing('/__test/throw-async', { status: 500 }));
  it('a handler that never answers (deadline)', () => leavesNothing('/__test/never', { status: 504, times: 6 }));
  it('a busy loop interrupted at the deadline', () => leavesNothing('/__test/busy-loop', { status: 504, times: 6 }));
  // JerryScript used to keep the promise of an async function aborted after an await
  // (patches/jerryscript/0001-release-async-promise-on-abort.patch)
  it('an endless await loop interrupted at the deadline', () => leavesNothing('/__test/await-loop', { status: 504, times: 6 }));
  it('a fetch still in flight at the response', async () => {
    const host = isRemote ? process.env.ISERE_TEST_HOST : undefined;
    if (!host) {
      await leavesNothing(`/__test/fetch-pending?url=${encodeURIComponent(`${server.url}/__test/slow?ms=100`)}`, { times: 10 });
      return;
    }

    // A peer on the test host leaves the board's four inbound connections for the requests under test.
    const peer = createServer((req, res) => {
      const later = setTimeout(() => res.end('slow response'), 100);
      res.once('close', () => clearTimeout(later));
    });
    await new Promise((resolve, reject) => {
      peer.once('error', reject);
      peer.listen(0, '0.0.0.0', resolve);
    });
    try {
      const slow = `http://${host}:${peer.address().port}/slow`;
      await leavesNothing(`/__test/fetch-pending?url=${encodeURIComponent(slow)}`, { times: 10 });
    } finally {
      await new Promise((resolve) => peer.close(resolve));
    }
  });
  // fails before it connects, so its socket watcher was never started
  it('a fetch to a host that does not resolve', () => leavesNothing('/__test/fetch?url=http%3A%2F%2Fno-such-host.invalid%2F', { status: 502, times: 10 }));
  it('a finished fetch', () => leavesNothing(() => `/__test/fetch?url=${encodeURIComponent(`${server.url}/.well-known/jwks.json`)}`, { times: 10 }));
  it('crypto.subtle with imported keys', () => leavesNothing('/__test/crypto'));
  it('a full JWT verification', async () => {
    const { sign } = await import('./lib/jwt.mjs');
    await leavesNothing('/verify', { times: 10, init: () => ({ headers: { authorization: `Bearer ${sign()}` } }) });
  });
});

describe('engine cleanup at shutdown', { skip: isRemote && 'reads the exit status' }, () => {
  it('frees the warm instance with nothing left in it after a mixed workload', async () => {
    const server = await startServer({ env: { ISERE_HANDLER_TIMEOUT_MS: '300' } });
    for (const path of ['/', '/__test/timers-pending', '/__test/promise-pending', '/__test/rejection-unhandled',
      '/__test/throw', '/__test/never', '/__test/interval', '/__test/crypto']) {
      await request(server.url, path, { timeoutMs: 10000 });
    }
    // a request still running when the server stops
    const running = request(server.url, '/__test/slow?ms=5000', { timeoutMs: 10000 }).catch((e) => e);
    await new Promise((r) => setTimeout(r, 50));
    const result = await server.stop();
    await running;
    assert.ok(!result.hung, 'server did not shut down on SIGINT');
    assert.equal(result.code, 0, `exit ${result.code} signal ${result.signal}\n${result.stderr.slice(-2000)}`);
    assert.ok(!/outlived their context|still alive|Assertion/.test(result.stderr), result.stderr.slice(-2000));
  });
});
