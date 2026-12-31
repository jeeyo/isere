// Cron triggers on one device, through tests/cron/app. Run with ISERE_BUILD_DIR set to that
// app's build and ISERE_BINARY=isere_cron.
import { describe, it, before, after } from 'node:test';
import assert from 'node:assert/strict';
import { setTimeout as sleep } from 'node:timers/promises';

import { startServer, metrics, isRemote } from '../e2e/lib/target.mjs';
import { request } from '../e2e/lib/http.mjs';

const skip = isRemote && 'needs the Linux build: environment variables';
const RARE = '0 0 L FEB *';

async function until(what, check, timeoutMs = 5000) {
  const deadline = Date.now() + timeoutMs;
  for (;;) {
    const value = await check();
    if (value) return value;
    if (Date.now() > deadline) throw new Error(`timed out waiting for ${what}`);
    await sleep(20);
  }
}

async function helpers(env) {
  const server = await startServer({ env });
  const get = async (path, options) => (await request(server.url, path, options)).body;
  return {
    server,
    log: async () => JSON.parse(await get('/log')),
    job: (name) => get(`/?job=${name}`, { method: 'POST' }),
    stats: async (cron = RARE) => (await metrics(server.url)).crons.find((c) => c.cron === cron),
    run: (time, cron = RARE) => request(server.url, `/__scheduled?time=${time}&cron=${encodeURIComponent(cron)}`),
  };
}

describe('scheduled()', { skip }, () => {
  let t;
  let time = 1_000_000;
  // a clock on which no minute comes, so that only the tests start runs; each run may take
  // 3 s, and each stretch of JS 1 s
  before(async () => {
    t = await helpers({ ISERE_TEST_SCHEDULED: '1', ISERE_CRON_CLOCK: '0,0', ISERE_CRON_LIMIT_MS: '3000' });
  });
  after(async () => {
    const { code, hung } = await t.server.stop();
    assert.deepEqual({ code, hung }, { code: 0, hung: false });
  });

  // runs a job once; what it changed in its cron's counters
  async function once(name) {
    await t.job(name);
    const before = await t.stats();
    time += 1000;
    assert.equal((await t.run(time)).status, 202);
    const now = await until(`the ${name} job to end`, async () => {
      const s = await t.stats();
      return s.runs > before.runs && s;
    });
    assert.equal(now.last_scheduled_ms, time);
    const log = (await t.log()).filter((e) => typeof e === 'string' || e[0] === RARE);
    return { failed: now.failed - before.failed, timed_out: now.timed_out - before.timed_out, log };
  }
  const ok = { failed: 0, timed_out: 0 };
  const failed = { failed: 1, timed_out: 0 };
  const timedOut = { failed: 0, timed_out: 1 };
  const own = () => [RARE, time, 'scheduled', 'hello'];

  it('gets the cron as written, the time it was due and env', async () => {
    assert.deepEqual(await once('note'), { ...ok, log: [own()] });
  });

  it('is over once everything given to waitUntil() is, also what is added meanwhile', async () => {
    assert.deepEqual(await once('wait'), { ...ok, log: [own(), 'first', 'second'] });
  });

  it('counts a run that throws, or whose promises reject, as failed', async () => {
    for (const job of ['throws', 'rejects', 'waitRejects']) {
      const { log, ...counts } = await once(job);
      assert.deepEqual(counts, failed, job);
    }
    assert.match(t.server.output(), /scheduled\(\) failed for "0 0 L FEB \*":.*thrown/);
    assert.match(t.server.output(), /in the background/);
  });

  it('stops a run that keeps the engine busy, at once or later', async () => {
    for (const job of ['busy', 'busyLater']) {
      const { log, ...counts } = await once(job);
      assert.deepEqual(counts, timedOut, job);
    }
    assert.deepEqual(await once('note'), { ...ok, log: [own()] });
  });

  it('may take longer than a request, in stretches', async () => {
    const { log, ...counts } = await once('stretches');
    assert.deepEqual(counts, ok);
  });

  it('ends a run that never settles at its limit, while requests are served', async () => {
    const start = Date.now();
    const run = once('never');
    await sleep(500);
    assert.equal((await t.stats()).running, true);
    const { log, ...counts } = await run;
    assert.deepEqual(counts, timedOut);
    assert.ok(Date.now() - start >= 2900, `ended after ${Date.now() - start} ms`);
  });

  it('can use fetch()', async () => {
    assert.deepEqual(await once('fetch'), { ...ok, log: [own(), 'fetch'] });
  });

  it('keeps promise continuations with the cron when HTTP resolves their promise', async () => {
    await t.job('shared');
    const before = await t.stats();
    await t.run(++time);
    await until('the cron to start', async () => (await t.stats()).running);
    assert.equal((await request(t.server.url, '/release')).body, 'released');
    const after = await until('the cron to finish promptly', async () => {
      const s = await t.stats();
      return s.runs > before.runs && s;
    }, 1000);
    assert.equal(after.timed_out, before.timed_out);
    assert.deepEqual(await t.log(), [own(), 'cron finished']);
  });

  it('leaves nothing running when it is over', async () => {
    await once('leftover');
    await sleep(400);
    assert.deepEqual((await t.log()).filter((e) => e === 'leftover'), []);
  });

  it('never overlaps itself, and only the latest run waits', async () => {
    await t.job('slow');
    const before = await t.stats();
    for (const at of [1, 2, 3]) await t.run(at);
    await until('two runs', async () => (await t.stats()).runs === before.runs + 2);
    await sleep(100);
    const now = await t.stats();
    assert.equal(now.skipped, before.skipped + 1);
    assert.equal(now.running, false);
    assert.deepEqual((await t.log()).filter((e) => e[0] === RARE).map((e) => e[1]), [1, 3]);
  });

  it('runs different crons at the same time', async () => {
    await t.job('slow');
    await t.run(1);
    await t.run(1, '*/2 * * * *');
    assert.equal((await t.stats()).running, true);
    assert.equal((await t.stats('*/2 * * * *')).running, true);
    await until('both to end', async () => !(await t.stats()).running && !(await t.stats('*/2 * * * *')).running);
  });

  it('keeps no memory', async () => {
    const inUse = async () => {
      // Allow the previous connection and any deferred cron cleanup to end.
      await sleep(30);
      const { device, js } = JSON.parse((await request(t.server.url, '/__metrics?gc=1')).body);
      return { device: device.heap_in_use, engine: js.heap_used };
    };
    for (let i = 0; i < 20; i++) await once(i % 2 ? 'note' : 'throws');
    const before = await inUse();
    for (let i = 0; i < 200; i++) await once(i % 2 ? 'note' : 'throws');
    const after = await inUse();
    for (const kind of ['device', 'engine']) {
      const grown = after[kind] - before[kind];
      assert.ok(grown < 4000, `${kind} heap grew ${grown} bytes after 200 runs`);
    }
  });

  it('survives a run that uses up the memory', async (test) => {
    if (t.server.version.engine !== 'jerryscript') {
      test.skip('JerryScript only: its heap has a limit');
      return;
    }
    const { log, ...counts } = await once('memory');
    assert.deepEqual(counts, failed);
    assert.deepEqual(await once('note'), { ...ok, log: [own()] });
  });

  it('answers 404 for a cron the app does not have', async () => {
    assert.equal((await t.run(1, '1 1 1 1 1')).status, 404);
  });
});

describe('the scheduler', { skip }, () => {
  it('starts each cron at its minutes, once', async () => {
    // a minute takes a second
    const start = Date.now();
    const t = await helpers({ ISERE_CRON_CLOCK: `${start},60` });
    try {
      await until('six runs', async () => (await t.log()).filter((e) => e[0] === '* * * * *').length >= 6, 10_000);
      const log = await t.log();
      const every = log.filter((e) => e[0] === '* * * * *').map((e) => e[1]);
      const even = log.filter((e) => e[0] === '*/2 * * * *').map((e) => e[1]);
      // the first is the first minute that began after the start
      assert.ok(every[0] > start && every[0] <= start + 180_000, `${every[0] - start} ms after the start`);
      every.forEach((ms, i) => assert.equal(ms, (Math.floor(every[0] / 60_000) + i) * 60_000));
      assert.deepEqual(even, every.filter((ms) => (ms / 60_000) % 2 === 0));
      assert.equal((await t.stats()).runs, 0);
    } finally {
      await t.server.stop();
    }
  });

  it('serves HTTP between the initial stretches of co-due crons', async () => {
    const start = Date.now();
    const speed = 60;
    const t = await helpers({ ISERE_CRON_CLOCK: `${start},${speed}` });
    try {
      await t.job('initialStretch');
      const minute = Math.ceil((start + speed * (Date.now() - start + 700)) / 120000) * 120000;
      const due = start + (minute - start) / speed;
      await sleep(Math.max(0, due - Date.now() + 120));
      const sawOne = await until('HTTP between the co-due crons', async () => {
        const ran = (await t.log()).filter((entry) => entry[1] === minute);
        assert.ok(ran.length < 2, 'both jobs ran before serving the waiting HTTP request');
        return ran.length === 1;
      }, 2000);
      assert.ok(sawOne);
      await until('both crons to run', async () => (await t.log()).filter((entry) => entry[1] === minute).length === 2);
    } finally {
      await t.server.stop();
    }
  });

  it('has no /__scheduled unless it is asked for', async () => {
    const t = await helpers({});
    try {
      // index.js answers
      assert.equal((await t.run(1)).status, 200);
      assert.equal((await t.stats()).runs, 0);
    } finally {
      await t.server.stop();
    }
  });

  it('shuts down cleanly in the middle of a run', async () => {
    const t = await helpers({ ISERE_TEST_SCHEDULED: '1' });
    try {
      await t.job('never');
      await t.run(1);
      await t.run(2);
      assert.equal((await t.stats()).running, true);
    } finally {
      const { code, hung } = await t.server.stop();
      assert.deepEqual({ code, hung }, { code: 0, hung: false });
    }
  });
});
