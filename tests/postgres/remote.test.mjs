// lib/postgres.js against a Postgres that already runs somewhere the server can reach (a LAN host,
// a hosted one), through examples/postgres (its POST /query). Runs on a Linux build or a board:
//
//   ISERE_PG_URL   postgres://user:password@host:port/db, without sslmode (the tests add it)
//   ISERE_PG_TLS   "verify-ca" (default) or "verify-full": the mode that should succeed. The
//                  server must trust the database's CA: on a board, build the example with
//                  -DPOSTGRES_CA_FILE=<pem>; on Linux, that or ISERE_CA_FILE.
//   ISERE_URL      the board (see tests/e2e/lib/target.mjs); otherwise a Linux build is started
//
// The database's certificate should not name the host in ISERE_PG_URL when ISERE_PG_TLS is
// verify-ca, so that verify-full is seen to fail.
import { describe, it, before, after } from 'node:test';
import assert from 'node:assert/strict';

import { startServer } from '../e2e/lib/target.mjs';
import { request } from '../e2e/lib/http.mjs';

const PG_URL = process.env.ISERE_PG_URL;
const TLS = process.env.ISERE_PG_TLS || 'verify-ca';
const skip = !PG_URL && 'needs ISERE_PG_URL';

const withMode = (mode) => PG_URL + (PG_URL.includes('?') ? '&' : '?') + 'sslmode=' + mode;

describe('lib/postgres.js against an existing Postgres', { skip }, () => {
  let server;
  before(async () => {
    server = await startServer();
  });
  after(async () => {
    await server.stop();
  });

  async function query(url, statements, options) {
    const res = await request(server.url, '/query', {
      method: 'POST', headers: { 'content-type': 'application/json' },
      body: JSON.stringify({ url, statements, options }), timeoutMs: 15000,
    });
    assert.equal(res.status, 200, res.body);
    return JSON.parse(res.body).results;
  }
  const one = async (url, text, values, options) => (await query(url, [{ text, values }], options))[0];
  const sslOf = 'select ssl, version, pg_backend_pid() as pid from pg_stat_ssl where pid = pg_backend_pid()';

  it('logs in with SCRAM-SHA-256 over plain TCP (sslmode=disable)', async () => {
    const r = await one(withMode('disable'), sslOf, [], { park: false });
    assert.equal(r.rows && r.rows[0].ssl, false, JSON.stringify(r));
  });

  it(`logs in over TLS, verifying the certificate (sslmode=${TLS})`, async () => {
    const r = await one(withMode(TLS), sslOf, [], { park: false });
    assert.equal(r.rows && r.rows[0].ssl, true, JSON.stringify(r));
    assert.match(r.rows[0].version, /^TLSv1\.[23]$/);
  });

  it('refuses a certificate that does not name the host (sslmode=verify-full)', { skip: TLS === 'verify-full' && 'the certificate names the host' }, async () => {
    const r = await one(withMode('verify-full'), 'select 1', [], { park: false });
    assert.equal(r.error, 'SocketError', JSON.stringify(r));
    assert.match(r.message, /certificate/);
  });

  it('round-trips parameters and the common types', async () => {
    const r = await one(withMode(TLS), 'select $1::text as t, $2::int8 as i, $3::bytea as b, $4::jsonb as j, 1.5::float8 as f, null::text as n',
      ['héllo ✓', 9007199254740993n.toString(), { $bytes: '00ff' }, { a: [1, 'two'] }]);
    assert.deepEqual(r.rows, [{ t: 'héllo ✓', i: '9007199254740993', b: { $bytes: '00ff' }, j: { a: [1, 'two'] }, f: 1.5, n: null }]);
  });

  it('reuses the parked connection in the next request', async () => {
    const a = await one(withMode(TLS), sslOf);
    const b = await one(withMode(TLS), sslOf);
    assert.equal(a.rows[0].ssl, true, JSON.stringify(a));
    assert.equal(b.rows[0].pid, a.rows[0].pid);
  });

  it('reports errors with their SQLSTATE, and the connection goes on', async () => {
    const r = await query(withMode(TLS), [{ text: 'select 1/0' }, { text: 'select 7 as seven' }]);
    assert.equal(r[0].code, '22012');
    assert.deepEqual(r[1].rows, [{ seven: 7 }]);
  });
});
