// A throwaway Postgres for tests: initdb into a temporary directory, SCRAM-SHA-256 for TCP
// logins, started on a free port and stopped (and deleted) after; with `tls` ({ key, cert }
// from tests/e2e/lib/tls.mjs) it also speaks TLS. Needs Postgres' server
// binaries (initdb, pg_ctl); run as root, they run as the postgres user.
import { execFileSync, spawnSync } from 'node:child_process';
import { chownSync, existsSync, mkdtempSync, readdirSync, rmSync, writeFileSync, chmodSync } from 'node:fs';
import net from 'node:net';
import { tmpdir } from 'node:os';
import path from 'node:path';

export const PASSWORD = 'p@ss w0rd!';

function binDir() {
  try {
    const dir = execFileSync('pg_config', ['--bindir'], { encoding: 'utf8' }).trim();
    if (existsSync(path.join(dir, 'initdb'))) return dir;
  } catch { /* not on PATH */ }
  const root = '/usr/lib/postgresql';
  if (existsSync(root)) {
    for (const v of readdirSync(root).sort().reverse()) {
      const dir = path.join(root, v, 'bin');
      if (existsSync(path.join(dir, 'initdb'))) return dir;
    }
  }
  for (const dir of ['/opt/homebrew/bin', '/usr/local/bin', '/usr/bin']) {
    if (existsSync(path.join(dir, 'initdb'))) return dir;
  }
  return null;
}

export const PG_BIN = binDir();

function freePort() {
  return new Promise((resolve) => {
    const s = net.createServer();
    s.listen(0, '127.0.0.1', () => { const { port } = s.address(); s.close(() => resolve(port)); });
  });
}

export async function startPostgres({ tls, tlsMin } = {}) {
  const asRoot = process.getuid && process.getuid() === 0;
  const dir = mkdtempSync(path.join(tmpdir(), 'isere-pg-'));
  chmodSync(dir, 0o777);
  const data = path.join(dir, 'data');
  const pwfile = path.join(dir, 'pw');
  writeFileSync(pwfile, PASSWORD + '\n');
  const owned = [dir, pwfile];
  let ssl = '';
  if (tls) {
    // Postgres refuses a key that others can read
    writeFileSync(path.join(dir, 'server.key'), tls.key, { mode: 0o600 });
    writeFileSync(path.join(dir, 'server.crt'), tls.cert);
    owned.push(path.join(dir, 'server.key'), path.join(dir, 'server.crt'));
    ssl = ` -c ssl=on -c ssl_cert_file=${dir}/server.crt -c ssl_key_file=${dir}/server.key`;
    if (tlsMin) ssl += ` -c ssl_min_protocol_version=${tlsMin}`;
  }
  if (asRoot) {
    const uid = Number(execFileSync('id', ['-u', 'postgres'], { encoding: 'utf8' }));
    const gid = Number(execFileSync('id', ['-g', 'postgres'], { encoding: 'utf8' }));
    for (const f of owned) chownSync(f, uid, gid);
  }
  const run = (bin, args) => {
    const [cmd, argv] = asRoot ? ['runuser', ['-u', 'postgres', '--', path.join(PG_BIN, bin), ...args]] : [path.join(PG_BIN, bin), args];
    const r = spawnSync(cmd, argv, { encoding: 'utf8' });
    if (r.status !== 0) throw new Error(`${bin} failed: ${r.stderr || r.stdout}`);
  };
  run('initdb', ['-D', data, '-U', 'postgres', '--pwfile', pwfile, '--auth-host=scram-sha-256', '--auth-local=trust', '-E', 'UTF8', '--no-locale']);
  const port = await freePort();
  run('pg_ctl', ['-D', data, '-w', '-l', path.join(dir, 'log'),
    '-o', `-p ${port} -k ${dir} -c listen_addresses=127.0.0.1 -c fsync=off${ssl}`, 'start']);
  return {
    port,
    url: `postgres://postgres:${encodeURIComponent(PASSWORD)}@127.0.0.1:${port}/postgres`,
    stop: () => {
      try { run('pg_ctl', ['-D', data, '-m', 'immediate', 'stop']); } catch { /* already gone */ }
      rmSync(dir, { recursive: true, force: true });
    },
  };
}
