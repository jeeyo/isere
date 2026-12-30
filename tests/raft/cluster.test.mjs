// Three isère processes that agree through src/raft (see cluster.mjs), while they are killed,
// paused and cut off from each other. Run with tools/raft.sh cluster, on Linux.
//
//   RAFT_CHAOS_SECONDS  how long the random test disturbs the cluster (default 20)
//   RAFT_CHAOS_SEED     repeats its choices (their timing still varies)

import assert from 'node:assert/strict';
import { readdirSync, readFileSync, rmSync, writeFileSync } from 'node:fs';
import path from 'node:path';
import { describe, it } from 'node:test';

import { Cluster, sleep } from './cluster.mjs';

function test(name, options, fn) {
  it(name, { timeout: 120_000 }, async () => {
    const c = await Cluster.start(options);
    try {
      await fn(c);
      for (const id of [1, 2, 3]) if (c.alive(id)) assert.equal((await c.stop(id)).code, 0);
      assert.deepEqual(c.problems, []);
    } catch (err) {
      err.message += `\n${c.problems.join('\n')}\n${await c.describe()}`;
      throw err;
    } finally {
      await c.close();
    }
  });
}

describe('three nodes', { concurrency: 3 }, () => {
  test('agree on a leader and on one log', {}, async (c) => {
    const leader = await c.leader();
    await c.addMany(leader, 'x', 100);
    // of every length, since the messages pad them
    for (let n = 1; n <= 20; n++) assert.equal(await c.propose(leader, 'abcdefghijklmnopqrstuvwxyz'.slice(0, n)), 'ok');
    const [follower] = c.others(leader);
    assert.equal(await c.propose(follower, 'to-a-follower'), 'refused');
    assert.equal((await c.check()).length, 121);
  });

  for (const [how, stop, back] of [
    ['killed', (c, id) => c.kill(id), (c, id) => c.startNode(id)],
    ['shut down', (c, id) => c.stop(id), (c, id) => c.startNode(id)],
    ['paused', (c, id) => c.pause(id), (c, id) => c.resume(id)],
    ['cut off', (c, id) => c.isolate([id], 'cut'), (c) => c.heal()],
    ['cut off silently', (c, id) => c.isolate([id], 'freeze'), (c) => c.heal()],
  ]) {
    test(`carry on without a leader that is ${how}, which then catches up`, {}, async (c) => {
      const old = await c.leader();
      await c.addMany(old, 'before', 20);
      await stop(c, old);
      const next = await c.leader(c.others(old));
      assert.notEqual(next, old);
      await c.addMany(next, 'without', 20);
      await back(c, old);
      const log = await c.check();
      assert.ok(log.length >= 41);
    });
  }

  for (const mode of ['cut', 'freeze']) {
    test(`a leader cut off from the others (${mode}) can't commit`, {}, async (c) => {
      const old = await c.leader();
      await c.addMany(old, 'before', 5);
      c.isolate([old], mode);
      const results = await Promise.all([1, 2, 3].map((i) => c.propose(old, `isolated-${i}`)));
      assert.ok(results.every((r) => r !== 'ok'), String(results));
      // it notices by itself that it has lost the others
      await c.until('the old leader to step down', async () => (await c.status(old)).state !== 'leader');
      assert.ok(!(await c.log(old)).some((text) => text.startsWith('isolated')));

      const next = await c.leader(c.others(old));
      await c.addMany(next, 'majority', 5);
      c.heal();
      const log = await c.check();
      // what it had taken on was replaced by what the majority agreed on
      assert.ok(!log.some((text) => text.startsWith('isolated')), String(log));
    });
  }

  test('nobody commits without a majority', {}, async (c) => {
    const leader = await c.leader();
    await c.addMany(leader, 'before', 5);
    for (const id of c.others(leader)) await c.kill(id);
    assert.notEqual(await c.propose(leader, 'alone', 3000), 'ok');
    await c.until('the leader to step down', async () => (await c.status(leader)).state !== 'leader');
    assert.equal((await c.log(leader)).length, 5);
    for (const id of c.others(leader)) await c.startNode(id);
    await c.check();
  });

  test('a follower that only half the messages reach disturbs nobody', {}, async (c) => {
    const leader = await c.leader();
    const [deaf] = c.others(leader);
    const { term } = await c.status(leader);
    for (const id of c.others(deaf)) c.link(id, deaf).set('freeze');  // it can still send
    await c.addMany(leader, 'x', 20);
    await sleep(3000);
    await c.addMany(leader, 'y', 20);
    // it asks before it starts an election, and the others know they have a leader
    const now = await c.status(leader);
    assert.equal(now.state, 'leader');
    assert.equal(now.term, term);
    c.heal();
    await c.check();
  });

  test('a connection that went dead without a word is replaced', {}, async (c) => {
    const leader = await c.leader();
    const [id] = c.others(leader);
    await c.addMany(leader, 'before', 5);
    c.isolate([id], 'lose');
    await c.addMany(leader, 'without', 5);
    c.heal();
    await c.until('it to catch up', async () => (await c.log(id)).length === 10);
    await c.check();
  });

  for (const which of ['to', 'from']) {
    test(`a dead connection ${which} the leader is replaced though the other direction works`, {}, async (c) => {
      const leader = await c.leader();
      const [id, third] = c.others(leader);
      const link = which === 'to' ? c.link(id, leader) : c.link(leader, id);
      link.set('lose');
      link.set('open');
      // now the two need each other's messages to agree on anything
      await c.kill(third);
      await c.check([leader, id]);
    });
  }

  test('a killed node remembers its term, vote and log', {}, async (c) => {
    // a few elections, so that there is something to remember
    for (let i = 0; i < 2; i++) {
      const id = await c.leader();
      await c.addMany(id, `round${i}`, 10);
      await c.kill(id);
      await c.leader(c.others(id));
      await c.startNode(id);
    }
    await c.check();
    const before = await Promise.all([1, 2, 3].map((id) => c.status(id)));
    assert.ok(before[0].term >= 3);
    assert.ok(before.filter((s) => s.votedFor !== 0).length >= 2);
    for (const id of [1, 2, 3]) await c.kill(id);
    for (const id of [1, 2, 3]) c.isolate([id], 'cut');   // so that none can ask the others
    for (const id of [1, 2, 3]) await c.startNode(id);
    for (const s of before) {
      const now = await c.status(s.id);
      assert.equal(now.term, s.term);
      assert.equal(now.votedFor, s.votedFor);
      assert.equal(now.lastIndex, s.lastIndex);
    }
    c.heal();
    await c.check();
  });

  test('all killed at once in the middle of writing lose nothing', {}, async (c) => {
    for (let round = 0; round < 4; round++) {
      const leader = await c.leader();
      let stop = false;
      let acknowledged = 0;
      const clients = [0, 1, 2].map(async (k) => {
        for (let i = 0; !stop; i++) {
          if (await c.propose(leader, `r${round}-${k}-${i}`) === 'ok') acknowledged++;
        }
      });
      await c.until('some entries', () => acknowledged > 30);
      await Promise.all([1, 2, 3].map((id) => c.kill(id)));
      stop = true;
      await Promise.all(clients);
      await Promise.all([1, 2, 3].map((id) => c.startNode(id)));
    }
    await c.check();
  });

  test('a node far behind gets a snapshot', { env: { ISERE_RAFT_SNAPSHOT: '20' } }, async (c) => {
    const leader = await c.leader();
    const [behind] = c.others(leader);
    await c.kill(behind);
    await c.addMany(leader, 'x', 150);
    await c.startNode(behind);
    await c.check();
    assert.ok((await c.status(behind)).restored > 0);
    // the log was trimmed, and everything is still there after a restart
    assert.ok(readdirSync(c.node(leader).dir).length < 60);
    await Promise.all([1, 2, 3].map((id) => c.kill(id)));
    await Promise.all([1, 2, 3].map((id) => c.startNode(id)));
    assert.equal((await c.check()).length, 152);
  });

  test('a node far behind gets its entries in several messages', { env: { ISERE_RAFT_MAX_MESSAGE: '1024' } }, async (c) => {
    const leader = await c.leader();
    const [behind] = c.others(leader);
    await c.kill(behind);
    await c.addMany(leader, 'y'.repeat(90), 100);
    await c.startNode(behind);
    await c.check();
    // too large for a message: refused or not, it mustn't stop the others
    await c.propose(leader, 'z'.repeat(2000), 1000);
    assert.ok([1, 2, 3].every((id) => c.alive(id)));
  });
});

describe('a node', { concurrency: 3 }, () => {
  test('ignores whoever lacks the key, and nonsense from those who have it', {}, async (c) => {
    const leader = await c.leader();
    const [victim, other] = c.others(leader);
    const { term } = await c.status(victim);
    const u64 = (...v) => Buffer.concat(v.map((x) => { const b = Buffer.alloc(8); b.writeBigUInt64LE(BigInt(x)); return b; }));
    // message types, from enum in dqlite's src/raft.h
    const [APPEND, VOTE, SNAPSHOT] = [1, 3, 5];
    // a vote for a term far ahead: accepted, it would unseat the leader
    const vote = Buffer.concat([u64(VOTE, 40), u64(term + 100, other, 999, term + 100, 1)]);
    const bad = {
      'no frame': Buffer.alloc(200, 'x'),
      'another key': Cluster.frame(other, victim, vote, { key: 'not the key of this cluster' }),
      'an unknown sender': Cluster.frame(9, victim, vote),
      'itself as the sender': Cluster.frame(victim, victim, vote),
      'another receiver': Cluster.frame(other, leader, vote),
      'too long': Cluster.frame(other, victim, vote, { len: 0x7fffffff }),
      'an unknown type': Cluster.frame(other, victim, Buffer.concat([u64(77, 8), u64(1)])),
      'a header past the end': Cluster.frame(other, victim, Buffer.concat([u64(VOTE, 4000), u64(1)])),
      'a short vote': Cluster.frame(other, victim, Buffer.concat([u64(VOTE, 8), u64(1)])),
      'more entries than there are': Cluster.frame(other, victim, Buffer.concat([u64(APPEND, 40), u64(1, 0, 0, 0, 1n << 40n)])),
      'an entry longer than the message': Cluster.frame(other, victim, Buffer.concat([u64(APPEND, 56), u64(1, 0, 0, 0, 1), u64(1, (1n << 56n) | 1n)])),
      'a configuration past the end': Cluster.frame(other, victim, Buffer.concat([u64(SNAPSHOT, 48), u64(1, 1, 1, 1, 1n << 60n, 0)])),
    };
    for (const [what, bytes] of Object.entries(bad)) assert.ok(await c.sendRaw(victim, bytes), what);
    const flipped = Cluster.frame(other, victim, vote);
    flipped[80] ^= 1;
    assert.ok(await c.sendRaw(victim, flipped), 'a changed byte');

    const s = await c.status(victim);
    assert.equal(s.rejected, Object.keys(bad).length + 1);
    assert.equal(s.term, term);
    assert.equal(await c.leader(), leader);

    // the same vote sent properly does get through, so it was refused for the right reasons
    await c.sendRaw(victim, Cluster.frame(other, victim, vote), 200);
    assert.equal((await c.status(victim)).term, term + 100);
    await c.check();
  });

  test('without the key can\'t take part', {}, async (c) => {
    const leader = await c.leader();
    const [id] = c.others(leader);
    await c.kill(id);
    await c.startNode(id, { ISERE_RAFT_KEY: 'a key of another cluster' });
    await c.addMany(leader, 'x', 10);
    await sleep(1500);
    assert.equal(await c.leader(c.others(id)), leader);
    assert.equal((await c.log(id)).length, 0);
    await c.kill(id);
    await c.startNode(id);
    await c.check();
  });

  test('that lost or damaged its storage doesn\'t start', {}, async (c) => {
    const leader = await c.leader();
    await c.addMany(leader, 'x', 10);
    const [lost, damaged] = c.others(leader);
    await c.kill(lost);
    rmSync(c.node(lost).dir, { recursive: true });
    await c.startNode(lost, {}, { wait: false });
    assert.notEqual((await c.node(lost).exited).code, 0);
    assert.match(c.node(lost).output, /storage is empty/);

    await c.kill(damaged);
    const file = path.join(c.node(damaged).dir, readdirSync(c.node(damaged).dir).find((f) => f.startsWith('raft-log-')));
    const bytes = readFileSync(file);
    bytes[bytes.length - 1] ^= 1;
    writeFileSync(file, bytes);
    await c.startNode(damaged, {}, { wait: false });
    assert.notEqual((await c.node(damaged).exited).code, 0);
    assert.match(c.node(damaged).output, /is damaged/);
  });

  test('whose storage is in use doesn\'t start a second time', {}, async (c) => {
    const n = c.node(1);
    const first = { child: n.child, exited: n.exited };
    // on another port, so that it gets as far as the storage
    await c.startNode(1, { ISERE_HTTP_PORT: '20999' }, { wait: false });
    assert.notEqual((await n.exited).code, 0);
    assert.match(n.output, /can't use/);
    Object.assign(n, first, { exit: null });
    first.child.once('close', (code, signal) => { n.exit = { code, signal }; });
    await c.check();
  });

  test('whose storage fails leaves, and the others carry on', {}, async (c) => {
    const leader = await c.leader();
    await c.addMany(leader, 'x', 10);
    rmSync(c.node(leader).dir, { recursive: true });
    const result = await c.propose(leader, 'unsaved');
    assert.notEqual(result, 'ok');
    await c.until('it to leave', async () => (await c.status(leader)).state === 'unavailable');
    const next = await c.leader(c.others(leader));
    await c.addMany(next, 'y', 10);
    await c.check(c.others(leader));
  });
});

describe('chaos', () => {
  test('nothing acknowledged is ever lost, whatever happens', { env: { ISERE_RAFT_SNAPSHOT: '100' } }, async (c) => {
    const seconds = Number(process.env.RAFT_CHAOS_SECONDS || 20);
    const seed = Number(process.env.RAFT_CHAOS_SEED || Math.floor(Math.random() * 1e9));
    let state = seed;
    const random = (n) => {
      state = (Math.imul(state, 1103515245) + 12345) >>> 0;
      return (state >>> 8) % n;
    };
    const deadline = Date.now() + seconds * 1000;
    const counts = {};

    let leader = await c.leader();
    const clients = [0, 1, 2, 3].map(async (k) => {
      for (let i = 0; Date.now() < deadline; i++) {
        const result = await c.propose(leader, `c${k}-${i}`, 1500);
        counts[result] = (counts[result] ?? 0) + 1;
        if (result !== 'ok') {
          // to another node, which may lead by now
          leader = 1 + random(3);
          await sleep(20);
        }
      }
    });
    const watcher = (async () => {
      while (Date.now() < deadline) {
        await Promise.all([1, 2, 3].map((id) => c.status(id)));  // throws on two leaders in a term
        await sleep(50);
      }
    })();

    const faults = [];
    const nemesis = (async () => {
      while (Date.now() < deadline) {
        // the leader half of the time, as far as we know
        const id = random(2) ? leader : 1 + random(3);
        const fault = ['kill', 'kill all', 'pause', 'cut', 'freeze', 'lose', 'one way', 'flap'][random(8)];
        faults.push(`${fault} ${id}`);
        const ms = 100 + random(1700);
        if (fault === 'kill') {
          await c.kill(id);
          await sleep(ms);
          await c.startNode(id);
        } else if (fault === 'kill all') {
          await Promise.all([1, 2, 3].map((i) => c.kill(i)));
          await Promise.all([1, 2, 3].map((i) => c.startNode(i)));
        } else if (fault === 'pause') {
          c.pause(id);
          await sleep(ms);
          c.resume(id);
        } else if (fault === 'flap') {
          for (let i = 0; i < 10; i++) {
            c.links[random(c.links.length)].set(['cut', 'freeze', 'open'][random(3)]);
            await sleep(ms / 10);
          }
        } else if (fault === 'one way') {
          c.link(id, c.others(id)[random(2)]).set(random(2) ? 'cut' : 'freeze');
          await sleep(ms);
        } else {
          c.isolate([id], fault);
          await sleep(ms);
        }
        c.heal();
        await sleep(random(700));
      }
    })();

    try {
      await Promise.all([...clients, watcher, nemesis]);
      const log = await c.check();
      console.log(`chaos: seed ${seed}, ${faults.length} faults, ${c.leaders.size} leaders, ${log.length} entries, ${JSON.stringify(counts)}`);
      assert.ok(counts.ok > 20, 'hardly anything was agreed');
    } catch (err) {
      err.message += `\nseed ${seed}; ${faults.join(', ')}`;
      throw err;
    }
  });
});
