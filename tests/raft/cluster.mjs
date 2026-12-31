// A cluster of isère processes built with ISERE_RAFT_TEST, on this computer.
//
// Each node reaches each other one through a proxy of its own, so a test can disturb any
// direction of any link:
//   cut     connections break and new ones are refused, as with a dead process
//   freeze  connections stay but nothing gets through, as with an unplugged cable; what was
//           sent meanwhile arrives after heal(), late
//   lose    as freeze, but these connections stay dead after heal(): only new ones work, as
//           when a router between the nodes forgot them

import { spawn } from 'node:child_process';
import { createHmac } from 'node:crypto';
import { mkdtempSync, rmSync } from 'node:fs';
import net from 'node:net';
import os from 'node:os';
import path from 'node:path';
import { setTimeout as sleep } from 'node:timers/promises';
import { fileURLToPath } from 'node:url';

const REPO = path.resolve(path.dirname(fileURLToPath(import.meta.url)), '../..');
const BUILD = process.env.ISERE_BUILD_DIR || path.join(REPO, 'build');
const KEY = 'a key for the tests of raft only';

export { sleep };

export class Link {
  constructor(from, to, targetPort) {
    this.from = from;
    this.to = to;
    this.targetPort = targetPort;
    this.mode = 'open';
    this.pairs = new Set();
    this.server = net.createServer((inner) => this.#accept(inner));
  }

  async listen() {
    await new Promise((resolve, reject) => this.server.once('error', reject).listen(0, '127.0.0.1', resolve));
    this.port = this.server.address().port;
  }

  #accept(inner) {
    if (this.mode === 'cut') return inner.resetAndDestroy();
    const outer = net.connect(this.targetPort, '127.0.0.1');
    const pair = { inner, outer, lost: this.mode === 'lose' };
    this.pairs.add(pair);
    const end = () => { inner.destroy(); outer.destroy(); this.pairs.delete(pair); };
    for (const [a, b] of [[inner, outer], [outer, inner]]) {
      a.setNoDelay(true);
      a.on('error', end).on('close', end);
      a.on('data', (data) => b.write(data));
      if (this.mode !== 'open') a.pause();
    }
  }

  set(mode) {
    this.mode = mode;
    for (const pair of this.pairs) {
      const { inner, outer } = pair;
      pair.lost ||= mode === 'lose';
      if (mode === 'cut') {
        inner.resetAndDestroy();
        outer.resetAndDestroy();
      } else {
        for (const s of [inner, outer]) mode === 'open' && !pair.lost ? s.resume() : s.pause();
      }
    }
  }

  close() {
    this.set('cut');
    this.server.close();
  }
}

// Below the range systems hand out for outgoing connections, so that nothing takes a node's
// port while it is down. No two clusters of this process get the same, and another process
// (the other engine's tests) most likely starts elsewhere.
let nextPort = 21000 + (process.pid % 50) * 200;
async function freePort() {
  for (;;) {
    const port = nextPort++;
    const free = await new Promise((resolve) => {
      const s = net.createServer().once('error', () => resolve(false)).listen(port, () => s.close(() => resolve(true)));
    });
    if (free) return port;
  }
}

// tests/cron/nodes/cluster.mjs has one of other nodes, which changes how they are started and
// asked for their state
export class Cluster {
  static binary = 'isere';
  static newEnv = { ISERE_RAFT_BOOTSTRAP: '1' };   // for a node's first start

  nodeEnv(n) {
    return {
      ISERE_RAFT_ID: String(n.id),
      ISERE_RAFT_PORT: String(n.raftPort),
      ISERE_RAFT_PEERS: this.links.filter((l) => l.from === n.id).map((l) => `${l.to}=127.0.0.1:${l.port}`).join(','),
      ISERE_RAFT_KEY: KEY,
      ISERE_RAFT_ELECTION_MS: '500',
    };
  }

  // `env` adds to every node's environment
  static async start({ size = 3, initiallyRunning = size, env = {} } = {}) {
    const c = new this();
    c.dir = mkdtempSync(path.join(process.env.RAFT_TEST_DIR || os.tmpdir(), 'isere-raft-'));
    c.env = env;
    c.leaders = new Map();   // term -> id, to notice two leaders in one term
    c.problems = [];         // crashes and what a sanitizer reports
    c.proposed = [];         // { text, from, to, result }: every proposal ever made
    const ports = [];
    while (ports.length < size * 2) ports.push(await freePort());
    c.nodes = Array.from({ length: size }, (_, i) => ({
      id: i + 1, httpPort: ports[i], raftPort: ports[size + i], child: null, output: '', dir: path.join(c.dir, `node${i + 1}`),
    }));
    c.links = [];
    for (const a of c.nodes) {
      for (const b of c.nodes) if (a !== b) c.links.push(new Link(a.id, b.id, b.raftPort));
    }
    await Promise.all(c.links.map((l) => l.listen()));
    try {
      await Promise.all(c.nodes.slice(0, initiallyRunning).map((n) => c.startNode(n.id, this.newEnv)));
    } catch (err) {
      await c.close();
      throw err;
    }
    return c;
  }

  node(id) { return this.nodes[id - 1]; }
  others(id) { return this.nodes.map((n) => n.id).filter((i) => i !== id); }

  async startNode(id, env = {}, { wait = true } = {}) {
    const n = this.node(id);
    n.output = '';
    n.exit = null;
    n.child = spawn(path.join(BUILD, this.constructor.binary), [], {
      env: {
        ...process.env,
        ISERE_HTTP_PORT: String(n.httpPort),
        ISERE_STORAGE_DIR: n.dir,
        ...this.nodeEnv(n),
        ...this.env,
        ...env,
      },
      stdio: ['ignore', 'pipe', 'pipe'],
    });
    const child = n.child;
    for (const s of [child.stdout, child.stderr]) s.on('data', (d) => { n.output += d; });
    n.exited = new Promise((resolve) => child.once('close', (code, signal) => {
      n.exit = { code, signal };
      // it only ends when told to, or refuses to start
      const report = n.output.match(/.*(Sanitizer|runtime error|[Aa]ssertion).*/);
      if (report || (signal !== null && signal !== 'SIGKILL') || code > 1) {
        this.problems.push(`node ${id} ended with ${signal ?? code}: ${report?.[0] ?? ''}\n${n.output.slice(-3000)}`);
      }
      resolve(n.exit);
    }));
    if (wait) {
      await this.until(`node ${id} to answer`, () => {
        if (n.exit !== null) throw new Error(`node ${id} didn't start\n${n.output.slice(-2000)}`);
        return this.status(id);
      });
    }
  }

  async #signal(id, signal) {
    const n = this.node(id);
    n.child.kill(signal);
    return n.exited;
  }
  kill(id) { return this.#signal(id, 'SIGKILL'); }
  stop(id) { return this.#signal(id, 'SIGTERM'); }
  pause(id) { this.node(id).child.kill('SIGSTOP'); }
  resume(id) { this.node(id).child.kill('SIGCONT'); }
  alive(id) { return this.node(id).exit === null; }

  // both directions of all links between `ids` and the rest
  isolate(ids, mode) {
    for (const l of this.links) if (ids.includes(l.from) !== ids.includes(l.to)) l.set(mode);
  }
  link(from, to) { return this.links.find((l) => l.from === from && l.to === to); }
  heal() { for (const l of this.links) l.set('open'); }

  async get(id, query = '', timeoutMs = 1000) {
    try {
      const res = await fetch(`http://127.0.0.1:${this.node(id).httpPort}/__raft${query}`, {
        signal: AbortSignal.timeout(timeoutMs), headers: { connection: 'close' },
      });
      return { status: res.status, body: await res.text() };
    } catch {
      return null;  // down, paused or restarting
    }
  }

  async status(id) {
    const res = await this.get(id);
    if (res === null) return null;
    const s = JSON.parse(res.body);
    if (s.state === 'leader') {
      const known = this.leaders.get(s.term);
      if (known !== undefined && known !== id) throw new Error(`two leaders in term ${s.term}: ${known} and ${id}`);
      this.leaders.set(s.term, id);
    }
    return s;
  }

  async log(id) {
    const res = await this.get(id, '?log', 5000);
    return res === null ? null : res.body.split('\n').slice(0, -1);
  }

  async until(what, check, timeoutMs = 10_000) {
    const deadline = Date.now() + timeoutMs;
    for (;;) {
      const value = await check();
      if (value) return value;
      if (Date.now() > deadline) throw new Error(`waited ${timeoutMs} ms for ${what}\n${await this.describe()}`);
      await sleep(25);
    }
  }

  async describe() {
    const lines = [];
    for (const n of this.nodes) {
      lines.push(`node ${n.id}: ${JSON.stringify(n.exit ?? await this.status(n.id))}\n${n.output.split('\n').slice(-6).join('\n')}`);
    }
    return lines.join('\n');
  }

  // the leader among `ids` that the others of them follow
  leader(ids = this.nodes.map((n) => n.id), timeoutMs) {
    return this.until(`nodes ${ids} to agree on a leader`, async () => {
      const all = await Promise.all(ids.map((id) => this.status(id)));
      const lead = all.find((s) => s?.state === 'leader');
      return lead && all.every((s) => s?.leader === lead.id && s.term === lead.term) && lead.id;
    }, timeoutMs);
  }

  // Asks node `id` to add `text`. The result is 'ok' once it is agreed, 'refused' when it
  // certainly wasn't taken, else what is known: it may or may not be in the log.
  async propose(id, text, timeoutMs = 5000) {
    const p = { text, from: Date.now(), to: Infinity, result: 'unknown' };
    this.proposed.push(p);
    const res = await this.get(id, `?propose=${text}`);
    if (res === null) return p.result;
    if (res.status === 409) return (p.result = 'refused');
    if (res.status !== 202) return p.result;
    const query = `?result=${JSON.parse(res.body).id}`;
    const deadline = Date.now() + timeoutMs;
    while (Date.now() < deadline) {
      const r = await this.get(id, query);
      if (r === null || r.status !== 200) return p.result;
      const { result } = JSON.parse(r.body);
      if (result !== 'pending') {
        p.result = result;
        if (result === 'ok') p.to = Date.now();
        return result;
      }
      await sleep(2);
    }
    return (p.result = 'pending');
  }

  // adds `n` strings through whichever node leads
  async addMany(id, prefix, n, parallel = 3) {
    let next = 0;
    await Promise.all(Array.from({ length: parallel }, async () => {
      while (next < n) {
        const text = `${prefix}-${next++}`;
        const result = await this.propose(id, text);
        if (result !== 'ok') throw new Error(`${text}: ${result}\n${await this.describe()}`);
      }
    }));
  }

  // All nodes end with the same log; it has everything that was acknowledged, once, in an
  // order that agrees with time; and nothing that was refused or never proposed.
  async check(ids = this.nodes.map((n) => n.id)) {
    await this.leader(ids);
    // an entry of the present term settles those of earlier ones
    await this.until('a last entry', async () => {
      const id = await this.leader(ids);
      return await this.propose(id, `last-${this.proposed.length}`) === 'ok';
    }, 15_000);
    const logs = await this.until(`nodes ${ids} to have the same log`, async () => {
      const all = await Promise.all(ids.map((id) => this.log(id)));
      return all.every((l) => l !== null && l.length === all[0].length) && all;
    }, 15_000);
    for (const l of logs) {
      const at = l.findIndex((text, i) => text !== logs[0][i]);
      if (at >= 0) throw new Error(`logs differ at ${at}: ${logs.map((x) => x[at])}`);
    }

    const position = new Map(logs[0].map((text, i) => [text, i]));
    if (position.size !== logs[0].length) throw new Error('an entry is in the log twice');
    const known = new Map(this.proposed.map((p) => [p.text, p]));
    for (const text of logs[0]) {
      if (!known.has(text)) throw new Error(`nobody proposed ${JSON.stringify(text)}`);
      if (known.get(text).result === 'refused') throw new Error(`${text} was refused, and is in the log`);
    }
    const lost = this.proposed.filter((p) => p.result === 'ok' && !position.has(p.text));
    if (lost.length > 0) throw new Error(`acknowledged and lost: ${lost.map((p) => p.text)}`);

    // of two entries, the one acknowledged before the other was proposed comes first
    const inLog = logs[0].map((text) => known.get(text));
    let latestStart = -Infinity;
    for (const p of inLog) {
      if (p.to < latestStart) throw new Error(`${p.text} comes after an entry proposed later`);
      latestStart = Math.max(latestStart, p.from);
    }
    return logs[0];
  }

  async close() {
    for (const n of this.nodes) if (n.child && n.exit === null) n.child.kill('SIGKILL');
    await Promise.all(this.nodes.map((n) => n.exited));  // of one never started: undefined
    for (const l of this.links) l.close();
    rmSync(this.dir, { recursive: true, force: true });
  }

  // a frame as src/raft/io.c expects it, with `change` applied to its fields
  static frame(from, to, message, { key = KEY, magic = 0x46415249, len = message.length } = {}) {
    const head = Buffer.alloc(24);
    head.writeUInt32LE(magic, 0);
    head.writeUInt32LE(len, 4);
    head.writeBigUInt64LE(BigInt(from), 8);
    head.writeBigUInt64LE(BigInt(to), 16);
    const signed = Buffer.concat([head, message]);
    return Buffer.concat([createHmac('sha256', key).update(signed).digest(), signed]);
  }

  // sends bytes to a node's Raft port, and waits until it hangs up; false if it doesn't
  sendRaw(id, bytes, timeoutMs = 1500) {
    return new Promise((resolve) => {
      const s = net.connect(this.node(id).raftPort, '127.0.0.1', () => s.write(bytes));
      const timer = setTimeout(() => { s.destroy(); resolve(false); }, timeoutMs);
      s.on('error', () => {}).on('close', () => { clearTimeout(timer); resolve(true); });
      s.resume();
    });
  }
}
