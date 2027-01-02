// Three nodes that share crons (src/cron_nodes.c), while they are killed, paused and cut off from
// each other. Run with tools/raft.sh crons, on Linux.
//
//   CRON_CHAOS_SECONDS  how long the random test disturbs them (default 40)
//   RAFT_CHAOS_SEED     repeats its choices (their timing still varies)

import assert from 'node:assert/strict';
import { readdir, readFile, rm, writeFile } from 'node:fs/promises';
import path from 'node:path';
import { describe, it } from 'node:test';

import { CronCluster, ELECTION_MS, EVERY, sleep } from './cluster.mjs';

function test(name, options, fn) {
  it(name, { timeout: 150_000 }, async () => {
    const c = await CronCluster.start(options);
    try {
      await fn(c);
      for (const id of [1, 2, 3]) if (c.alive(id)) assert.equal((await c.stop(id)).code, 0);
      assert.deepEqual(c.problems, []);
    } catch (err) {
      err.message += `\n${c.problems.join('\n')}\n${await c.describe()}\n${c.history()}`;
      throw err;
    } finally {
      await c.close();
    }
  });
}

// the first minute whose run is certain: the nodes know their crons, and agree on a leader
async function begin(c) {
  const leader = await c.leader();
  await c.until('a first run', () => c.runs.some((r) => r.end !== null));
  return { leader, first: c.runs[0].minute };
}

describe('three nodes that share crons', { concurrency: 3 }, () => {
  test('wait for every device on first start', { initiallyRunning: 2 }, async (c) => {
    await sleep(4 * ELECTION_MS);
    for (const id of [1, 2]) {
      const state = await c.status(id);
      assert.equal(state.state, 'forming');
      assert.equal(state.voting, false);
    }
    assert.deepEqual(c.runs, []);
    await c.startNode(3);
    await begin(c);
    for (const id of [1, 2, 3]) {
      assert.equal((await c.status(id)).voting, true);
    }
  });

  test('a device with erased storage votes only after catching up', {}, async (c) => {
    const { leader, first } = await begin(c);
    const [erased, offline] = c.others(leader);
    await c.untilDone(first + 2);
    await Promise.all([c.stop(erased), c.stop(offline)]);
    await rm(c.node(erased).dir, { recursive: true, force: true });
    await c.startNode(erased);
    await sleep(4 * ELECTION_MS);
    const waiting = await c.status(erased);
    assert.equal(waiting.state, 'forming');
    assert.equal(waiting.voting, false);
    await c.startNode(offline);
    await c.until('the erased device to vote again', async () => (await c.status(erased))?.voting);
    await c.stop(erased);
    await c.startNode(erased);
    assert.equal((await c.status(erased)).voting, true);
    const elected = await c.leader();
    const backup = c.others(elected).find((id) => id !== erased);
    await c.stop(backup ?? offline);
    const after = c.minute();
    await c.untilDone(after + 2);
    assert.equal(c.runs.filter((run) => run.cron === EVERY && run.minute === first).length, 1);
  });

  test('run each once, on the leader', {}, async (c) => {
    const { leader, first } = await begin(c);
    await c.untilDone(first + 7);
    c.check(first, first + 7);
    assert.ok(c.runs.every((r) => r.node === leader));
    for (const id of [1, 2, 3]) {
      const m = await c.metrics(id);
      assert.deepEqual([m.nodes.self, m.nodes.leader, m.nodes.of], [c.address(id), c.address(leader), 3]);
      assert.equal(m.crons[0].runs > 0, id === leader);
    }
  });

  test('does not start a slot if the claimant dies before dispatch', {}, async (c) => {
    const { leader, first } = await begin(c);
    const pauseFile = c.claimPauseFile(leader);
    await writeFile(pauseFile, '');
    const match = await c.until('the leader to commit a claim and pause',
      () => c.node(leader).output.match(/test paused after committing cron minute (\d+)/));
    const claimed = Number(match[1]);
    await c.kill(leader);
    await rm(pauseFile);
    await c.leader(c.others(leader));
    await c.untilDone(claimed + 3);
    assert.equal(c.runs.some((r) => r.minute === claimed), false);
    c.check(first, claimed + 3, (_, minute) => Math.abs(minute - claimed) <= 1);
  });

  test('a fast leader cannot commit future minutes', { speed: 30 }, async (c) => {
    const { first } = await begin(c);
    await Promise.all([1, 2, 3].map((id) => c.stop(id)));
    const start = c.clockStart - Math.round(30 * 60000 / (c.speed - 1));
    await c.startNode(1, { ISERE_CRON_CLOCK: `${start},${c.speed}`, ISERE_NODES_ELECTION_MS: '250' });
    for (const id of [2, 3]) await c.startNode(id, { ISERE_NODES_ELECTION_MS: '1800' });
    assert.equal(await c.leader(), 1);
    await c.until('the fast leader to refuse new claims',
      () => c.node(1).output.includes('waiting for a majority with clocks within one minute'));
    await sleep(1200);
    assert.equal(c.runs.some((r) => r.minute > c.minute()), false);
    await c.kill(1);
    await c.leader([2, 3]);
    const back = c.minute();
    await c.untilDone(back + 2);
    c.check(first, back + 2, (_, minute) => minute > first && minute <= back);
  });

  for (const [how, stop, back] of [
    ['killed', (c, id) => c.kill(id), (c, id) => c.startNode(id)],
    ['shut down', (c, id) => c.stop(id), (c, id) => c.startNode(id)],
    ['paused', (c, id) => c.pause(id), (c, id) => c.resume(id)],
    ['cut off', (c, id) => c.isolate([id], 'cut'), (c) => c.heal()],
    ['cut off silently', (c, id) => c.isolate([id], 'freeze'), (c) => c.heal()],
  ]) {
    test(`carry on without repeating a run when the leader is ${how} during a run`, { takes: 600 }, async (c) => {
      const { leader, first } = await begin(c);
      const interrupted = await c.until('a run to begin', () => c.runs.at(-1).end === null && c.runs.at(-1));
      await stop(c, leader);
      await c.leader(c.others(leader));
      await c.untilDone(interrupted.minute + 4);
      await back(c, leader);
      await c.leader();
      const next = c.minute() + 2;
      await c.untilDone(next);
      // A failure can interrupt a batch after its claims committed. Successful steady-state
      // runs before and after the failure still complete, and nothing ever starts twice.
      c.check(first, next, (_, minute) => Math.abs(minute - interrupted.minute) <= 2);
      assert.equal(c.runs.filter((r) => r.cron === interrupted.cron && r.minute === interrupted.minute).length, 1);
    });
  }

  test('run nothing without a majority, serve HTTP, and then make up for what was missed', {}, async (c) => {
    const { leader, first } = await begin(c);
    const others = c.others(leader);
    await c.untilDone(first + 1);
    await Promise.all(others.map((id) => c.kill(id)));
    const alone = Date.now();
    await sleep(3500);
    assert.deepEqual(c.runs.filter((r) => r.start > alone + 3 * ELECTION_MS / 10 + 150), []);
    assert.equal((await fetch(`http://127.0.0.1:${c.node(leader).httpPort}/`)).status, 200);
    await c.until('it to notice', async () => (await c.status(leader)).state !== 'leader');
    await Promise.all(others.map((id) => c.startNode(id)));
    await c.leader();
    const back = c.minute();
    await c.untilDone(back + 2);
    // less than five minutes: all of them
    c.check(first, back + 2);
  });

  test('after a longer outage make up for the last minutes only', {}, async (c) => {
    const { first } = await begin(c);
    await c.untilDone(first + 3);
    await Promise.all([1, 2, 3].map((id) => c.kill(id)));
    const off = c.minute();
    const before = c.runs.length;
    c.passes(30);
    await Promise.all([1, 2, 3].map((id) => c.startNode(id)));
    const back = c.minute();
    await c.untilDone(back + 3);
    const minutes = c.runs.slice(before).map((r) => r.minute);
    assert.ok(!minutes.some((m) => m < back - 5), `made up for too much, or forgot what had ended: ${off} ${back}`);
    for (let m = back - 3; m <= back + 3; m++) assert.ok(minutes.includes(m), `${m} was missed`);
  });

  test('go by the addresses, not their order, and start over with others', {}, async (c) => {
    const { leader, first } = await begin(c);
    const [id, other] = c.others(leader);
    await c.stop(id);
    const reversed = c.nodeEnv(c.node(id)).ISERE_NODES.split(',').reverse().join(',');
    await c.startNode(id, { ISERE_NODES: reversed });
    await c.until('it to follow', async () => (await c.status(id)).leader === leader);
    // now its vote is needed
    await c.kill(other);
    const now = c.minute();
    await c.untilDone(now + 3);
    c.check(first, now + 3);

    await c.stop(id);
    const fewer = reversed.split(',').filter((a) => !a.startsWith(c.address(other))).join(',');
    await c.startNode(id, { ISERE_NODES: fewer });
    assert.match(c.node(id).output, /other nodes than before/);
    await sleep(1500);
    const s = await c.status(id);
    assert.deepEqual([s.leader, s.of], [0, 2]);   // the other one still has the old list
  });
});

describe('one of them', { concurrency: 3 }, () => {
  test('ignores whoever lacks the key, and nonsense from those who have it', {}, async (c) => {
    const { leader } = await begin(c);
    const [victim, other] = c.others(leader);
    const { term } = await c.status(victim);
    const u64 = (...v) => Buffer.concat(v.map((x) => { const b = Buffer.alloc(8); b.writeBigUInt64LE(BigInt(x)); return b; }));
    const prefix = c.prefix(victim);
    const frame = (from, to, message, change) =>
      CronCluster.frame(from, to, Buffer.concat([prefix, message]), { key: c.key, ...change });
    // message types, from enum in dqlite's src/raft.h
    const [APPEND, VOTE, SNAPSHOT] = [1, 3, 5];
    // a vote for a term far ahead: accepted, it would unseat the leader
    const vote = Buffer.concat([u64(VOTE, 40), u64(term + 100, other, 999999, term + 100, 1)]);
    const changed = frame(other, victim, vote);
    changed[changed.length - 1] ^= 1;
    const bad = {
      'no frame': Buffer.alloc(200, 'x'),
      'another key': frame(other, victim, vote, { key: 'not the key of this cluster' }),
      'a changed byte': changed,
      'an unknown sender': frame(9, victim, vote),
      'itself as the sender': frame(victim, victim, vote),
      'another receiver': frame(other, leader, vote),
      'too long': frame(other, victim, vote, { len: 0x7fffffff }),
      'an unknown type': frame(other, victim, Buffer.concat([u64(77, 8), u64(1)])),
      'a header past the end': frame(other, victim, Buffer.concat([u64(VOTE, 4000), u64(1)])),
      'a short vote': frame(other, victim, Buffer.concat([u64(VOTE, 8), u64(1)])),
      'more entries than there are': frame(other, victim, Buffer.concat([u64(APPEND, 40), u64(1, 0, 0, 0, 1n << 40n)])),
      'an entry longer than the message': frame(other, victim, Buffer.concat([u64(APPEND, 56), u64(1, 0, 0, 0, 1), u64(1, (1n << 56n) | 1n)])),
      'a configuration past the end': frame(other, victim, Buffer.concat([u64(SNAPSHOT, 48), u64(1, 1, 1, 1, 1n << 60n, 0)])),
    };
    for (const [what, bytes] of Object.entries(bad)) assert.ok(await c.sendRaw(victim, bytes), what);
    // from another founding of the same nodes: it says hello instead of hanging up
    const stranger = Buffer.concat([Buffer.alloc(56, 7), prefix.subarray(56), vote]);
    await c.sendRaw(victim, CronCluster.frame(other, victim, stranger, { key: c.key }), 200);
    assert.equal((await c.status(victim)).term, term);
    assert.equal(await c.leader(), leader);

    // the same vote sent properly does get through, so it was refused for the right reasons
    await c.sendRaw(victim, frame(other, victim, vote), 200);
    assert.ok((await c.status(victim)).term >= term + 100);
    await c.leader();
    await c.untilDone(c.minute() + 2);
  });

  test('whose storage is damaged runs no crons, and still serves HTTP', {}, async (c) => {
    const { leader } = await begin(c);
    const [id] = c.others(leader);
    await c.kill(id);
    const log = (await readdir(c.node(id).dir)).find((f) => f.startsWith('raft-log-'));
    const file = path.join(c.node(id).dir, log);
    const bytes = await readFile(file);
    bytes[bytes.length - 1] ^= 1;
    await writeFile(file, bytes);
    await c.startNode(id);
    await c.until('it to give up', async () => (await c.status(id))?.state === 'failed');
    assert.match(c.node(id).output, /is damaged/);
    await c.untilDone(c.minute() + 2);
    assert.equal(await c.leader(c.others(id)), leader);
  });

  test('whose storage is in use leaves it to the process that has it', {}, async (c) => {
    await begin(c);
    const n = c.node(1);
    const first = { child: n.child, exited: n.exited, httpPort: n.httpPort };
    n.httpPort = await c.freePort();
    await c.startNode(1);
    await c.until('the second to give up', async () => (await c.status(1))?.state === 'failed');
    assert.match(n.output, /can't use the storage/);
    assert.equal((await c.stop(1)).code, 0);
    Object.assign(n, first, { exit: null });
    first.child.once('close', (code, signal) => { n.exit = { code, signal }; });
    await c.leader();
    await c.untilDone(c.minute() + 2);
  });

  test('whose storage fails leaves the crons to the others', {}, async (c) => {
    const { leader } = await begin(c);
    await rm(c.node(leader).dir, { recursive: true });
    await c.until('it to give up', async () => (await c.status(leader))?.state === 'failed');
    await c.leader(c.others(leader));
    const from = c.minute() + 1;
    await c.untilDone(from + 2);
    assert.ok(c.runs.filter((r) => r.minute >= from).every((r) => r.node !== leader));
  });
});

describe('chaos', () => {
  test('no slot starts twice under faults and runs resume afterward', { speed: 30, takes: 300 }, async (c) => {
    const seconds = Number(process.env.CRON_CHAOS_SECONDS || 40);
    const seed = Number(process.env.RAFT_CHAOS_SEED || Math.floor(Math.random() * 1e9));
    let state = seed;
    const random = (n) => {
      state = (Math.imul(state, 1103515245) + 12345) >>> 0;
      return (state >>> 8) % n;
    };
    const { first } = await begin(c);
    const deadline = Date.now() + seconds * 1000;
    const faults = [];
    let watching = true;
    const watcher = (async () => {
      while (watching) {
        await Promise.all([1, 2, 3].map((id) => c.status(id)));  // throws on two leaders in a term
        await sleep(50);
      }
    })();

    try {
      while (Date.now() < deadline) {
        const statuses = await Promise.all([1, 2, 3].map((id) => c.status(id)));
        const leader = statuses.find((s) => s?.state === 'leader')?.id ?? 1;
        const id = random(3) ? leader : 1 + random(3);
        const kind = ['kill', 'kill all', 'stop', 'pause', 'cut', 'freeze', 'lose', 'one way'][random(8)];
        const fault = { kind, id, from: Date.now() };
        faults.push(fault);
        const ms = 100 + random(1700);
        if (kind === 'kill' || kind === 'stop') {
          await c[kind](id);
          await sleep(ms);
          await c.startNode(id);
        } else if (kind === 'kill all') {
          await Promise.all([1, 2, 3].map((i) => c.kill(i)));
          await Promise.all([1, 2, 3].map((i) => c.startNode(i)));
        } else if (kind === 'pause') {
          c.pause(id);
          await sleep(ms);
          c.resume(id);
        } else if (kind === 'one way') {
          c.link(id, c.others(id)[random(2)]).set(random(2) ? 'cut' : 'freeze');
          await sleep(ms);
        } else {
          c.isolate([id], kind);
          await sleep(ms);
        }
        c.heal();
        fault.to = Date.now();
        await sleep(3500 + random(2500));  // to elect a leader, and for it to begin
      }
      const last = c.minute();
      await c.untilDone(last + 1);
      watching = false;
      await watcher;
      c.check(first, last + 1, () => true);
      console.log(`chaos: seed ${seed}, ${faults.length} faults, ${c.leaders.size} leaders, ${c.runs.length} runs`);
      assert.ok(c.runs.some((r) => r.cron === EVERY && r.minute > last && r.end !== null));
    } catch (err) {
      watching = false;
      err.message += `\nseed ${seed}; ${faults.map((f) => `${f.kind} ${f.id} +${f.from - c.clockStart}-${f.to - c.clockStart}`).join(', ')}`;
      throw err;
    }
  });
});
