#!/usr/bin/env node
// What lib/postgres.js costs on a server running examples/postgres (a board or a Linux build),
// against a Postgres it can reach:
//
//   ISERE_URL=http://<board>:8080 ISERE_PG_URL=postgres://user:pw@host/db node tools/pg_bench.mjs [--tls verify-ca] [--load-s 30]
//
// From the server's own Server-Timing (wall and cpu, ms), the median of several requests:
//   - a new plain connection: TCP, SCRAM-SHA-256 login, one-row query
//   - a new TLS connection: the same plus SSLRequest and the TLS handshake
//   - a parked TLS connection: the one-row query alone
// so TLS ≈ new TLS − new plain, and login ≈ new plain − parked. Then a load test of
// sequential one-row queries on the parked connection, and /__metrics: the JS heap,
// index.js's resident size (the client and the example) and heap_min_free.
// The database password is never printed.

const BASE = (process.env.ISERE_URL || 'http://127.0.0.1:8080').replace(/\/$/, '');
const PG = process.env.ISERE_PG_URL;
if (!PG) {
  console.error('set ISERE_PG_URL');
  process.exit(2);
}
let tls = 'verify-ca';
let loadS = 30;
for (let i = 2; i < process.argv.length; i++) {
  if (process.argv[i] === '--tls') tls = process.argv[++i];
  else if (process.argv[i] === '--load-s') loadS = Number(process.argv[++i]);
}
const RUNS = 7;
const url = (mode) => PG + (PG.includes('?') ? '&' : '?') + 'sslmode=' + mode;

async function query(mode, park) {
  const res = await fetch(BASE + '/query', {
    method: 'POST',
    headers: { 'content-type': 'application/json' },
    body: JSON.stringify({ url: url(mode), statements: [{ text: 'select 1 as one' }], options: park ? {} : { park: false } }),
  });
  const body = await res.json();
  const r = body.results && body.results[0];
  if (!r || !r.rows) throw new Error('query failed: ' + JSON.stringify(r));
  const timing = Object.fromEntries((res.headers.get('server-timing') || '').split(',').map((p) => {
    const m = p.trim().match(/^(\w+);(?:dur=([\d.]+)|desc="?(\d+)"?)/);
    return m ? [m[1], Number(m[2] || m[3])] : [];
  }));
  return timing;
}

const median = (xs) => { const s = [...xs].sort((a, b) => a - b); return s[Math.floor(s.length / 2)]; };
async function measure(name, mode, park) {
  const t = [];
  for (let i = 0; i < RUNS; i++) t.push(await query(mode, park));
  const row = { name, wall: median(t.map((x) => x.wall)), cpu: median(t.map((x) => x.cpu)), peak: Math.max(...t.map((x) => x.peak)) };
  console.log(`${name.padEnd(28)} wall ${row.wall.toFixed(1).padStart(8)} ms   cpu ${row.cpu.toFixed(1).padStart(8)} ms   peak C heap ${row.peak} B`);
  return row;
}

const metrics = async () => (await fetch(BASE + '/__metrics?gc=1')).json();

const version = await (await fetch(BASE + '/__version')).json();
console.log(`${version.name} ${version.version} (${version.build}, ${version.runtime}) at ${BASE}, TLS ${tls}, median of ${RUNS}\n`);

const plain = await measure('new plain connection', 'disable', false);
const fresh = await measure(`new TLS connection`, tls, false);
await query(tls, true);
const parked = await measure('parked TLS connection', tls, true);
console.log(`\nTLS handshake ≈ ${(fresh.wall - plain.wall).toFixed(0)} ms, login (SCRAM) ≈ ${(plain.wall - parked.wall).toFixed(0)} ms (wall)`);

const before = await metrics();
let n = 0;
const walls = [];
const end = Date.now() + loadS * 1000;
while (Date.now() < end) {
  walls.push((await query(tls, true)).wall);
  n++;
}
const after = await metrics();
const route = after.routes.find((r) => r.path === '*') || {};
console.log(`\nload: ${n} sequential queries on the parked connection in ${loadS} s, p50 ${median(walls).toFixed(1)} ms, max ${Math.max(...walls).toFixed(1)} ms`);
console.log(`JS heap used ${after.js.heap_used} B (restarts ${after.js.restarts}), index.js resident ${route.resident} B`);
console.log(`C heap: free ${after.device.heap_free} of ${after.device.heap_size} B, min free ${after.device.heap_min_free} B (before the load: ${before.device.heap_min_free} B)`);
