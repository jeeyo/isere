// lib/postgres.js against a real Postgres, through examples/postgres (its POST /query).
// Run with ISERE_BUILD_DIR set to that example's build and ISERE_BINARY=isere_postgres.
import { describe, it, before, after } from 'node:test';
import assert from 'node:assert/strict';
import { readFileSync, writeFileSync } from 'node:fs';
import net from 'node:net';
import path from 'node:path';

import { startServer, isRemote } from '../e2e/lib/target.mjs';
import { request } from '../e2e/lib/http.mjs';
import { startPostgres, PG_BIN } from './lib.mjs';
import { testCertificates } from '../e2e/lib/tls.mjs';
import { hasOpenssl } from '../e2e/lib/jwt.mjs';

const skip = (isRemote && 'needs a Postgres the board can reach') || (!PG_BIN && 'needs Postgres (initdb, pg_ctl)');

describe('lib/postgres.js', { skip }, () => {
  let pg, server;
  before(async () => {
    pg = await startPostgres();
    server = await startServer({ env: { ISERE_CONFIG: JSON.stringify({ DATABASE_URL: pg.url }) } });
  });
  after(async () => {
    await server.stop();
    pg.stop();
  });

  async function query(body) {
    const res = await request(server.url, '/query', {
      method: 'POST', headers: { 'content-type': 'application/json' }, body: JSON.stringify(body), timeoutMs: 10000,
    });
    assert.equal(res.status, 200, res.body);
    return JSON.parse(res.body);
  }
  const one = async (text, values, options) => {
    const r = await query({ statements: [{ text, values }], options });
    return r.results[0];
  };

  it('logs in with SCRAM-SHA-256 and answers GET /', async () => {
    const res = await request(server.url, '/', { timeoutMs: 10000 });
    assert.equal(res.status, 200, res.body);
    assert.match(JSON.parse(res.body).version, /^PostgreSQL /);
  });

  it('refuses a wrong password with 28P01', async () => {
    const r = await query({ url: pg.url.replace(/:[^:@]*@/, ':wrong@'), statements: [{ text: 'select 1' }] });
    assert.equal(r.results[0].error, 'PostgresError');
    assert.equal(r.results[0].code, '28P01');
  });

  it('decodes the common types', async () => {
    const r = await one(`select 1::int2 as a, 2::int4 as b, 9007199254740993::int8 as c, 1.5::float8 as d,
      12.30::numeric as e, true as f, null::text as g, '{"x":[1,2]}'::jsonb as h, '\\xdeadbeef'::bytea as i,
      'héllo ✓'::text as j, 3::oid as k`);
    assert.deepEqual(r.rows, [{
      a: 1, b: 2, c: '9007199254740993', d: 1.5, e: '12.30', f: true, g: null, h: { x: [1, 2] },
      i: { $bytes: 'deadbeef' }, j: 'héllo ✓', k: 3,
    }]);
    assert.deepEqual(r.columns, ['a', 'b', 'c', 'd', 'e', 'f', 'g', 'h', 'i', 'j', 'k']);
    assert.equal(r.command, 'SELECT');
    assert.equal(r.count, 1);
    assert.deepEqual((await one('select 9007199254740993::int8 as c', [], { bigint: true })).rows, [{ c: { $bigint: '9007199254740993' } }]);
  });

  it('sends values as parameters, never as SQL', async () => {
    const evil = "x'); drop table pg_class; --";
    const r = await one('select $1::text as t, $2::int as i, $3::bytea as b, $4::jsonb as j, $5::bool as f, $6::text is null as n',
      [evil, 42, { $bytes: '00ff' }, { a: [1, 'two'] }, false, null]);
    assert.deepEqual(r.rows, [{ t: evil, i: 42, b: { $bytes: '00ff' }, j: { a: [1, 'two'] }, f: false, n: true }]);
  });

  it('reports errors with their SQLSTATE, and the connection goes on', async () => {
    const r = await query({ statements: [{ text: 'select 1/0' }, { text: 'selec 1' }, { text: 'select 7 as seven' }] });
    assert.equal(r.results[0].code, '22012');
    assert.match(r.results[0].message, /division by zero/);
    assert.equal(r.results[1].code, '42601');
    assert.deepEqual(r.results[2].rows, [{ seven: 7 }]);
  });

  it('commits a transaction, and rolls one back when it throws', async () => {
    await one('create table if not exists t_tx (n int)');
    await one('truncate t_tx');
    const failed = await query({ transaction: true, fail: true, statements: [{ text: 'insert into t_tx values (1)' }] });
    assert.equal(failed.outcome.message, 'deliberate failure');
    assert.equal((await one('select count(*)::int as n from t_tx')).rows[0].n, 0);
    const ok = await query({ transaction: true, statements: [{ text: 'insert into t_tx values (1), (2)' }] });
    assert.equal(ok.outcome, 'ok');
    assert.equal(ok.results[0].command, 'INSERT');
    assert.equal(ok.results[0].count, 2);
    assert.equal((await one('select count(*)::int as n from t_tx')).rows[0].n, 2);
  });

  it('has the rest of the postgres.js API: helpers, fragments, savepoints, arrays', async () => {
    const res = await request(server.url, '/api', { timeoutMs: 10000 });
    assert.equal(res.status, 200, res.body);
    assert.deepEqual(JSON.parse(res.body), {
      inserted: 3,
      rows: [
        { id: 1, name: 'Ada', tags: ['a "quoted" one', 'b,c'], extra: [1, { two: 2 }], born: '1970-01-01T00:00:00.000Z' },
        { id: 2, name: 'Bea', tags: [], extra: null, born: null },
        { id: 3, name: 'Cid', tags: ['x', null], extra: { x: 1 }, born: '1999-12-31T00:00:00.000Z' },
      ],
      fragment: [{ id: 2, name: 'Bea' }],
      any: [1, 3],
      values: [[1, 'Ada'], [2, 'Bea']],
      savepoint: '22012',
      afterSavepoint: 3,
      several: [{ a: 1 }, { b: 2 }],
      array: [1, 2],
      undefinedValue: 'UNDEFINED_VALUE',
      notTagged: 'NOT_TAGGED_CALL',
      caught: '22012',
      never: 0,
    });
  });

  it('decodes dates and arrays', async () => {
    const r = await one(`select '2026-01-31 12:34:56.789012+07'::timestamptz as a, '2026-01-31 12:34:56'::timestamp as b,
      '{{1,2},{3,null}}'::int[] as c, array[1.5, 2]::numeric[] as d, '{t,f}'::bool[] as e, 'infinity'::timestamp is null as f`);
    assert.deepEqual(r.rows, [{
      a: { $date: '2026-01-31T05:34:56.789Z' }, b: { $date: '2026-01-31T12:34:56.000Z' },
      c: [[1, 2], [3, null]], d: ['1.5', '2'], e: [true, false], f: false,
    }]);
  });

  it('refuses COPY from the client, and the connection goes on', async () => {
    const r = await query({ statements: [
      { text: 'create temporary table t_copy (n int)' }, { text: 'copy t_copy from stdin' }, { text: 'select 7 as seven' }] });
    assert.equal(r.results[0].count, null);
    assert.equal(r.results[1].code, '57014');
    assert.deepEqual(r.results[2].rows, [{ seven: 7 }]);
  });

  it('reads results larger than a socket read', async () => {
    const r = await one("select repeat('x', 1000) as s from generate_series(1, 20)", [], { max_result_bytes: 64 * 1024 });
    assert.equal(r.rows.length, 20);
    assert.equal(r.rows[19].s.length, 1000);
  });

  it('keeps a connection for the next request, unless parking is off', async () => {
    const pid = async (options) => (await one('select pg_backend_pid() as p', [], options)).rows[0].p;
    const first = await pid();
    assert.equal(await pid(), first, 'the second request got the parked connection');
    assert.notEqual(await pid({ park: false }), first, 'with parking off, a new connection');
  });

  it('replaces a parked connection the server dropped', async () => {
    const pid = async () => (await one('select pg_backend_pid() as p')).rows[0].p;
    const parked = await pid();
    // from another connection: end the parked one's backend
    await one('select pg_terminate_backend($1)', [parked], { park: false });
    await new Promise((r) => setTimeout(r, 200));
    const next = await pid();
    assert.notEqual(next, parked);
    assert.equal(await pid(), next);
  });

  it('refuses results over the row or byte limit, and the connection goes on', async () => {
    const r = await query({
      options: { max_rows: 100, max_result_bytes: 2000 },
      statements: [
        { text: 'select * from generate_series(1, 101)' },
        { text: "select repeat('y', 3000) as s" },
        { text: 'select count(*)::int as n from generate_series(1, 101)' },
      ],
    });
    assert.match(r.results[0].message, /over 100 rows/);
    assert.match(r.results[1].message, /over 2000 bytes/);
    assert.deepEqual(r.results[2].rows, [{ n: 101 }]);
  });

  it('decodes numbers of every size', async () => {
    const r = await one(`select 0::int4 as a, '-2147483648'::int4 as b, 4294967295::oid as c, -0.1::float8 as d,
      1.7976931348623157e308::float8 as e, 5e-324::float8 as f, 1e-7::float4 as g, 'NaN'::float8 as h, '-Infinity'::float8 as i`);
    assert.deepEqual(r.rows, [{ a: 0, b: -2147483648, c: 4294967295, d: -0.1, e: 1.7976931348623157e308, f: 5e-324, g: 1e-7, h: null, i: null }]);
  });

  it('decodes columns with the same name once, the last one winning', async () => {
    const r = await one(`select '"x"'::json as a, '{"y":1}'::json as a, 5 as b, '{1}'::int[] as b`);
    assert.deepEqual(r.rows, [{ a: { y: 1 }, b: [1] }]);
  });

  describe('with a server that misbehaves', () => {
    const msg = (type, ...parts) => {
      const body = Buffer.concat(parts.map((p) => typeof p === 'string' ? Buffer.from(p + '\0') : Buffer.from(p)));
      const head = Buffer.alloc(5);
      head.write(type);
      head.writeInt32BE(body.length + 4, 1);
      return Buffer.concat([head, body]);
    };
    const ready = msg('Z', [0x49]);
    const column = msg('T', [0, 1], 'n', [0, 0, 0, 0, 0, 0, 0, 0, 0, 23, 0, 4, 255, 255, 255, 255, 0, 0]);
    const row = (n) => msg('D', [0, 1, 0, 0, 0, 1, 48 + n]);
    const answer = (n) => Buffer.concat([msg('1'), msg('2'), column, row(n), msg('C', 'SELECT 1'), ready]);

    // login(socket) answers the startup message; onQuery(socket, connection, count) each query
    async function fake(login, onQuery, run) {
      const seen = { connections: 0, queries: 0 };
      const sockets = new Set();
      const srv = net.createServer((socket) => {
        const connection = ++seen.connections;
        sockets.add(socket);
        socket.on('error', () => {});
        let started = false;
        socket.on('data', (data) => {
          if (!started) { started = true; login(socket); return; }
          if (data[0] === 0x50) onQuery(socket, connection, ++seen.queries);      // Parse
          else if (data[0] === 0x70) socket.emit('password');
        });
      });
      await new Promise((r) => srv.listen(0, '127.0.0.1', r));
      try {
        await run(`postgres://u:p@127.0.0.1:${srv.address().port}/db`, seen);
      } finally {
        for (const s of sockets) s.destroy();
        srv.close();
      }
    }
    const trust = (socket) => socket.write(Buffer.concat([msg('R', [0, 0, 0, 0]), ready]));
    const select = { text: 'select n' };

    it('refuses a login that skips the proof of the password', async () => {
      await fake((socket) => {
        socket.write(msg('R', [0, 0, 0, 10], 'SCRAM-SHA-256', [0]));
        socket.once('password', () => trust(socket));
      }, (socket) => socket.write(answer(1)), async (url, seen) => {
        const r = await query({ url, statements: [select] });
        assert.equal(r.results[0].code, 'SASL_SIGNATURE_MISMATCH');
        assert.equal(seen.queries, 0);
      });
    });

    it('drops a connection whose answer broke off, instead of keeping it', async () => {
      // two columns in the row where one was announced, and an answer left over behind it
      const bad = Buffer.concat([msg('1'), msg('2'), column, msg('D', [0, 2, 0, 0, 0, 1, 57, 255, 255, 255, 255])]);
      await fake(trust, (socket, connection) => socket.write(connection === 1 ? Buffer.concat([bad, answer(9)]) : answer(1)),
        async (url, seen) => {
          const r = await query({ url, statements: [select, select] });
          assert.match(r.results[0].message, /bad DataRow/);
          assert.deepEqual(r.results[1].rows, [{ n: 1 }]);
          assert.deepEqual((await query({ url, statements: [select] })).results[0].rows, [{ n: 1 }]);
          assert.equal(seen.connections, 2, 'the second connection was kept for the next request');
        });
    });

    it('does not send a statement again once the server has begun to answer it', async () => {
      await fake(trust, (socket, connection, count) => count === 1 ? socket.write(answer(1)) : socket.end(msg('1')),
        async (url, seen) => {
          assert.deepEqual((await query({ url, statements: [select] })).results[0].rows, [{ n: 1 }]);
          const r = await query({ url, statements: [select] });          // on the parked connection
          assert.equal(r.results[0].code, 'CONNECTION_CLOSED');
          assert.deepEqual(seen, { connections: 1, queries: 2 });
        });
    });
  });
});

describe('lib/postgres.js over TLS', { skip: skip || (!hasOpenssl() && 'needs the openssl CLI') }, () => {
  // tls13Pg accepts only TLS 1.3, and its certificate names another host
  let certs, pg, plainPg, tls13Pg, caFile, server;
  // the certificate is for localhost; sslmode=require is what a hosted Postgres gets
  const overTls = (url, mode = 'require') => url.replace('127.0.0.1', 'localhost') + '?sslmode=' + mode;

  before(async () => {
    certs = testCertificates();
    const other = testCertificates({ names: ['db.internal'] });
    pg = await startPostgres({ tls: certs });
    plainPg = await startPostgres();
    tls13Pg = await startPostgres({ tls: other, tlsMin: 'TLSv1.3' });
    caFile = path.join(path.dirname(certs.ca), 'both.pem');
    writeFileSync(caFile, readFileSync(certs.ca, 'utf8') + readFileSync(other.ca, 'utf8'));
    server = await startServer({
      env: { ISERE_CONFIG: JSON.stringify({ DATABASE_URL: overTls(pg.url) }), ISERE_CA_FILE: caFile },
    });
  });
  after(async () => {
    await server.stop();
    pg.stop();
    plainPg.stop();
    tls13Pg.stop();
  });

  async function query(url, text) {
    const res = await request(server.url, '/query', {
      method: 'POST', headers: { 'content-type': 'application/json' },
      body: JSON.stringify({ url, statements: [{ text }] }), timeoutMs: 10000,
    });
    assert.equal(res.status, 200, res.body);
    return JSON.parse(res.body).results[0];
  }
  const sslOf = 'select ssl, version from pg_stat_ssl where pid = pg_backend_pid()';

  it('logs in and queries over TLS after SSLRequest, with sslmode=require', async () => {
    const res = await request(server.url, '/', { timeoutMs: 10000 });
    assert.equal(res.status, 200, res.body);
    const r = await query(overTls(pg.url), sslOf);
    assert.equal(r.rows[0].ssl, true, JSON.stringify(r));
    assert.match(r.rows[0].version, /^TLSv1\.[23]$/);
  });

  it('stays plain with sslmode=disable, even where TLS is on offer', async () => {
    const r = await query(overTls(pg.url, 'disable'), sslOf);
    assert.equal(r.rows[0].ssl, false, JSON.stringify(r));
  });

  it('refuses a server without TLS when sslmode asks for it', async () => {
    const r = await query(overTls(plainPg.url), 'select 1');
    assert.equal(r.error, 'Error');
    assert.match(r.message, /does not support TLS/);
  });

  it('speaks TLS 1.3, and verify-ca accepts a certificate for another name', async () => {
    const r = await query(tls13Pg.url + '?sslmode=verify-ca', sslOf);
    assert.equal(r.rows && r.rows[0].ssl, true, JSON.stringify(r));
    assert.equal(r.rows[0].version, 'TLSv1.3');
  });

  it('parks a TLS connection for the next request', async () => {
    const pid = 'select pg_backend_pid() as pid'
    const a = await query(overTls(pg.url), pid);
    const b = await query(overTls(pg.url), pid);
    assert.equal(b.rows[0].pid, a.rows[0].pid, JSON.stringify([a, b]));
  });

  it('refuses a certificate for another name with sslmode=require or verify-full', async () => {
    for (const mode of ['require', 'verify-full']) {
      const r = await query(tls13Pg.url + '?sslmode=' + mode, 'select 1');
      assert.equal(r.error, 'SocketError', JSON.stringify(r));
      assert.match(r.message, /certificate/);
    }
  });

  it('refuses a server whose certificate it cannot verify', async () => {
    await server.stop();
    // without ISERE_CA_FILE, the default CA bundle doesn't know the test CA
    server = await startServer({ env: { ISERE_CONFIG: JSON.stringify({ DATABASE_URL: overTls(pg.url) }) } });
    const r = await query(overTls(pg.url), 'select 1');
    assert.equal(r.error, 'SocketError', JSON.stringify(r));
    assert.match(r.message, /certificate/);
  });
});
