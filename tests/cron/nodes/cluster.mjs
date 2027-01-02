// A cluster of isère processes that share the crons of app/.
// Their clock is fast, and each run tells the recorder here when it starts and ends. Runs reach
// it whatever happens to the links between the nodes.

import { createHmac } from 'node:crypto';
import { readFileSync } from 'node:fs';
import http from 'node:http';
import { join } from 'node:path';

import { Cluster, sleep } from './processes.mjs';

export { sleep };

export const ELECTION_MS = 500;
export const LIMIT_MS = 1000;
export const EVERY = '* * * * *';
export const THIRD = '*/3 * * * *';

export class CronCluster extends Cluster {
  static binary = 'isere_cron_nodes';

  static async start({ takes = 100, speed = 60, ...options } = {}) {
    const recorder = http.createServer();
    await new Promise((resolve) => recorder.listen(0, '127.0.0.1', resolve));
    CronCluster.next = { recorder, takes, speed, clockStart: Date.now(), runs: [] };
    return super.start(options);
  }

  // set before super.start() makes the first node, and nothing awaits in between
  constructor() {
    super();
    Object.assign(this, CronCluster.next);
    this.recorder.on('request', (req, res) => {
      let body = '';
      req.on('data', (d) => { body += d; }).on('end', () => {
        res.end('ok');
        const { node, cron, time } = JSON.parse(body);
        const minute = time / 60000;
        if (req.url === '/start') {
          this.runs.push({ node, cron, minute, start: Date.now(), end: null });
        } else {
          const run = this.runs.findLast((r) => r.node === node && r.cron === cron && r.minute === minute);
          run.end = Date.now();
        }
      });
    });
  }

  address(id) { return `127.0.0.1:${this.node(id).raftPort}`; }

  // what the nodes sign their messages with: the key in the build (tools/raft.sh) and their list,
  // which goes by address. The IDs in a message count in that order, as the ones here do.
  get key() {
    const list = `isere nodes 1 ${this.nodes.map((n) => `${this.address(n.id)},`).join('')}`;
    return createHmac('sha256', 'for-these-tests-only').update(list).digest();
  }

  // what precedes every Raft message: the founders' storage IDs, from node `id`'s founding record
  // (isere_join_state_t), and the sender's clock
  prefix(id) {
    const clock = Buffer.alloc(8);
    clock.writeBigUInt64LE(BigInt(Math.floor(this.clockStart + (Date.now() - this.clockStart) * this.speed)));
    return Buffer.concat([readFileSync(join(this.node(id).dir, 'raft-join')).subarray(16, 16 + 7 * 8), clock]);
  }

  claimPauseFile(id) { return join(this.node(id).dir, 'pause-after-claim'); }

  nodeEnv(n) {
    return {
      ISERE_NODES: this.nodes.map((m) => (m === n ? this.address(m.id)
        : `${this.address(m.id)}=127.0.0.1:${this.link(n.id, m.id).port}`)).join(','),
      ISERE_NODE: this.address(n.id),
      ISERE_NODES_ELECTION_MS: String(ELECTION_MS),
      ISERE_CRON_LIMIT_MS: String(LIMIT_MS),
      ISERE_TEST_CRON_CLAIM_PAUSE: this.claimPauseFile(n.id),
      ISERE_CRON_CLOCK: `${this.clockStart},${this.speed}`,
      ISERE_CONFIG: JSON.stringify({ recorder: `http://127.0.0.1:${this.recorder.address().port}`, node: n.id, takes: this.takes }),
      ISERE_NDJSON: '0',
    };
  }

  async metrics(id) {
    try {
      const res = await fetch(`http://127.0.0.1:${this.node(id).httpPort}/__metrics`, {
        signal: AbortSignal.timeout(1000), headers: { connection: 'close' },
      });
      return await res.json();
    } catch {
      return null;  // down, paused or restarting
    }
  }

  async status(id) {
    const m = await this.metrics(id);
    if (m === null) return null;
    const s = { ...m.nodes, id, leader: this.nodes.find((n) => this.address(n.id) === m.nodes.leader)?.id ?? 0 };
    if (s.state === 'leader') {
      const known = this.leaders.get(s.term);
      if (known !== undefined && known !== id) throw new Error(`two leaders in term ${s.term}: ${known} and ${id}`);
      this.leaders.set(s.term, id);
    }
    return s;
  }

  // the minute on the nodes' clock, and the time of day here when one begins
  minute(at = Date.now()) { return Math.floor((this.clockStart + (at - this.clockStart) * this.speed) / 60000); }
  beginsAt(minute) { return this.clockStart + (minute * 60000 - this.clockStart) / this.speed; }

  // moves the clock forward, for the nodes that start from now on
  passes(minutes) { this.clockStart -= Math.round(minutes * 60000 / (this.speed - 1)); }

  done(cron, minute) { return this.runs.some((r) => r.cron === cron && r.minute === minute && r.end !== null); }
  untilDone(minute, timeoutMs = 15_000) {
    return this.until(`the run of minute ${minute}`, () => this.done(EVERY, minute), timeoutMs);
  }

  // Every expected run finished. An interrupted run may be absent, and no slot can start twice.
  check(first, last, canMiss = () => false) {
    for (let minute = first; minute <= last; minute++) {
      for (const cron of minute % 3 === 0 ? [EVERY, THIRD] : [EVERY]) {
        if (!this.done(cron, minute) && !canMiss(cron, minute)) throw new Error(`"${cron}" never ran for minute ${minute}\n${this.history()}`);
      }
    }
    const seen = new Set();
    for (const r of this.runs) {
      if (r.cron === THIRD && r.minute % 3 !== 0) throw new Error(`"${THIRD}" ran for minute ${r.minute}`);
      if (r.start < this.beginsAt(r.minute) - 5) throw new Error(`minute ${r.minute} ran early`);
      const slot = `${r.cron}:${r.minute}`;
      if (seen.has(slot)) throw new Error(`"${r.cron}" ran twice for minute ${r.minute}\n${this.history()}`);
      seen.add(slot);
    }
  }

  history() {
    return this.runs.map((r) => `+${r.start - this.clockStart} node ${r.node} ${r.cron} ${r.minute} ${r.end ? r.end - r.start : 'no end'}`).join('\n');
  }

  async close() {
    await super.close();
    this.recorder.closeAllConnections();
    this.recorder.close();
  }
}
