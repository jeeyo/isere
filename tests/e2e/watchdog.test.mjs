// The watchdog (src/watchdog.c). On Linux a thread stands in for the hardware and ends the
// process with this exit code, where a board would be reset.

import { after, describe, it } from 'node:test';
import assert from 'node:assert/strict';
import { setTimeout as sleep } from 'node:timers/promises';

import { request } from './lib/http.mjs';
import { startServer, metrics, isRemote } from './lib/target.mjs';

const TIMEOUT_MS = 1500;
const EXIT_CODE = 70;

describe('watchdog', { skip: isRemote && 'ends the server, and needs its own settings' }, () => {
  let server;
  const start = async (env = {}) => {
    server = await startServer({ env: { ISERE_WATCHDOG_MS: String(TIMEOUT_MS), ...env } });
    return server.url;
  };
  after(async () => { if (server) await server.stop(); });

  it('leaves a server alone that is idle, busy or running JS for longer than its timeout', async () => {
    const url = await start({ ISERE_HANDLER_TIMEOUT_MS: String(2 * TIMEOUT_MS) });
    await sleep(1.5 * TIMEOUT_MS);
    const loop = await request(url, '/__test/busy-loop', { timeoutMs: 10_000 });
    assert.equal(loop.status, 504);
    assert.equal((await request(url, '/')).status, 200);
    assert.equal((await metrics(url)).device.watchdog_reset, false);
    assert.equal((await server.stop()).code, 0);
  });

  it('ends a server that hangs', async () => {
    const url = await start();
    const began = Date.now();
    await assert.rejects(request(url, `/__test/spin?ms=${10 * TIMEOUT_MS}`, { timeoutMs: 20_000 }));
    const took = Date.now() - began;
    assert.ok(took >= TIMEOUT_MS - 200 && took < 3 * TIMEOUT_MS, `took ${took} ms`);
    const { code, stderr } = await server.stop();
    assert.equal(code, EXIT_CODE);
    assert.match(stderr, /the watchdog ends the process/);
  });

  it('ends a server that cannot start a JS engine again, though it still answers', async (t) => {
    const url = await start({ ISERE_TEST_ENGINES: '1' });
    if (server.version.engine !== 'jerryscript') {
      await server.stop();
      t.skip('only JerryScript replaces its engine');
      return;
    }
    assert.equal((await request(url, '/__test/alloc-heavy')).status, 500);
    assert.equal((await request(url, '/')).status, 500);
    assert.equal((await request(url, '/__version')).status, 200);
    await sleep(2 * TIMEOUT_MS);
    assert.equal((await server.stop()).code, EXIT_CODE);
  });

  it('leaves a server alone that started another engine', async (t) => {
    const url = await start({ ISERE_TEST_ENGINES: '2' });
    if (server.version.engine !== 'jerryscript') {
      await server.stop();
      t.skip('only JerryScript replaces its engine');
      return;
    }
    assert.equal((await request(url, '/__test/alloc-heavy')).status, 500);
    await sleep(2 * TIMEOUT_MS);
    assert.equal((await request(url, '/')).status, 200);
    assert.equal((await server.stop()).code, 0);
  });
});
