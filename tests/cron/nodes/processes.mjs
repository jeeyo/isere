// Several isère processes on this computer that talk to each other. cluster.mjs says what they run
// and how to ask for their state: status().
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

const REPO = path.resolve(path.dirname(fileURLToPath(import.meta.url)), '../../..');
const BUILD = process.env.ISERE_BUILD_DIR || path.join(REPO, 'build-raft/crons');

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

export class Cluster {
  freePort() { return freePort(); }

  // `env` adds to every node's environment
  static async start({ size = 3, initiallyRunning = size, env = {} } = {}) {
    const c = new this();
    c.dir = mkdtempSync(path.join(os.tmpdir(), 'isere-nodes-'));
    c.env = env;
    c.leaders = new Map();   // term -> id, to notice two leaders in one term
    c.problems = [];         // crashes and what a sanitizer reports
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
      await Promise.all(c.nodes.slice(0, initiallyRunning).map((n) => c.startNode(n.id)));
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

  async close() {
    for (const n of this.nodes) if (n.child && n.exit === null) n.child.kill('SIGKILL');
    await Promise.all(this.nodes.map((n) => n.exited));  // of one never started: undefined
    for (const l of this.links) l.close();
    rmSync(this.dir, { recursive: true, force: true });
  }

  // a frame as src/raft/io.c expects it, with `change` applied to its fields
  static frame(from, to, message, { key, magic = 0x43415249, len = message.length }) {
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
