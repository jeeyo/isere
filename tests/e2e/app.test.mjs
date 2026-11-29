// The app's shape (criterion 1): files in the app directory are served as they are,
// without a JS engine, and index.js answers everything else; a failing request fails
// alone and frees its memory.
import { describe, it, before, after } from 'node:test';
import assert from 'node:assert/strict';

import { startServer, metrics, route, isRemote } from './lib/target.mjs';
import { request } from './lib/http.mjs';

describe('app (warm engine)', () => {
  let server;
  before(async () => { server = await startServer(); });
  after(async () => { await server.stop(); });

  it('serves files as they are and every other path through index.js', async () => {
    assert.equal((await request(server.url, '/')).body, 'hello from isère\n');
    assert.equal((await request(server.url, '/verify')).status, 401);
    assert.equal((await request(server.url, '/.well-known/jwks.json')).headers['content-type'], 'application/json');
    assert.equal((await request(server.url, '/__calibrate/noop')).body, 'ok\n');
    const file = await request(server.url, '/t_asset.bin');
    assert.equal(file.status, 200);
    assert.equal(file.headers['content-type'], 'application/octet-stream');
    assert.equal(Number(file.headers['content-length']), 13 + 256);
  });

  it('does not serve modules, config.json or dotfiles', async () => {
    for (const path of ['/index.js', '/verify.js', '/config.json', '/.not-served']) {
      assert.equal((await request(server.url, path)).status, 404, path);
    }
  });

  it('answers 405 for a file with another method, and leaves the rest to index.js', async () => {
    const res = await request(server.url, '/.well-known/jwks.json', { method: 'POST', body: 'x' });
    assert.equal(res.status, 405);
    assert.equal(res.headers.allow, 'GET, HEAD');
    assert.equal((await request(server.url, '/__metrics', { method: 'DELETE' })).status, 405);
    // index.js's own answer
    assert.equal((await request(server.url, '/verify', { method: 'POST', body: 'x' })).status, 405);
  });

  it('matches files exactly, without the query', async () => {
    assert.equal((await request(server.url, '/.well-known/jwks.json?a=b')).status, 200);
    assert.equal((await request(server.url, '/.well-known/jwks.json/')).status, 404);
    assert.equal((await request(server.url, '/T_ASSET.BIN')).status, 404);
    assert.equal((await request(server.url, '/?a=b')).status, 200);
  });

  it('reads an app asset in slices, without loading it whole', async () => {
    const res = await request(server.url, '/__test/asset');
    assert.equal(res.status, 200, res.body);
    const got = JSON.parse(res.body);
    assert.equal(got.byteLength, 13 + 256);
    assert.equal(got.text, 'isère asset\n');
    assert.deepEqual(got.bytes, [250, 251, 252, 253, 254, 255]);
    assert.equal(got.whole, 13 + 256);
    assert.equal(got.outOfRange, 'RangeError');
    assert.equal(got.missing, null);
    assert.deepEqual(got.canParse, [true, false]);
  });

  it('keeps module state between requests', async () => {
    const a = JSON.parse((await request(server.url, '/__test/state')).body).count;
    const b = JSON.parse((await request(server.url, '/__test/state')).body).count;
    assert.equal(b, a + 1);
  });

  it('reports the resident memory of index.js, and none for files', async () => {
    const m = await metrics(server.url);
    assert.ok(route(m, '*').resident > 0, 'index.js reports no resident memory');
    assert.equal(route(m, '/.well-known/jwks.json').resident, 0);
  });

  it('a throwing request returns 5xx and gives its memory back', async () => {
    const heap = async () => {
      const m = JSON.parse((await request(server.url, '/__metrics?gc=1')).body);
      return { device: m.device.heap_in_use, engine: m.js.heap_used };
    };
    // settle the heap after warm-up allocations
    for (let i = 0; i < 20; i++) await request(server.url, '/__test/throw');
    const before = await heap();
    const errorsBefore = route(await metrics(server.url), '*').errors;
    const N = 200;
    for (let i = 0; i < N; i++) assert.equal((await request(server.url, '/__test/throw')).status, 500);
    const after = await heap();
    for (const kind of ['device', 'engine']) {
      const perRequest = (after[kind] - before[kind]) / N;
      assert.ok(perRequest < 64, `${kind} heap grew ${perRequest.toFixed(1)} bytes per failed request`);
    }
    assert.ok(route(await metrics(server.url), '*').errors - errorsBefore >= N);
    assert.equal((await request(server.url, '/')).status, 200);
  });
});

describe('app (cold engine)', { skip: isRemote && 'needs ISERE_JS_MODE on the Linux build' }, () => {
  let server;
  before(async () => { server = await startServer({ env: { ISERE_JS_MODE: 'cold' } }); });
  after(async () => { await server.stop(); });

  it('runs in cold mode', () => {
    assert.equal(server.version.js_mode, 'cold');
  });

  it('never creates an engine instance for files or built-ins', async () => {
    const before = (await metrics(server.url)).js.instances_created;
    for (let i = 0; i < 10; i++) {
      assert.equal((await request(server.url, '/.well-known/jwks.json')).status, 200);
      assert.equal((await request(server.url, '/.well-known/jwks.json', { method: 'PUT', body: '' })).status, 405);
      assert.equal((await request(server.url, '/__version')).status, 200);
    }
    assert.equal((await metrics(server.url)).js.instances_created, before);
  });
  it('creates and frees one instance per JS request', async () => {
    const before = (await metrics(server.url)).js;
    for (let i = 0; i < 5; i++) assert.equal((await request(server.url, '/')).status, 200);
    const after = (await metrics(server.url)).js;
    assert.equal(after.instances_created - before.instances_created, 5);
    assert.equal(after.instances_freed - before.instances_freed, 5);
  });

  it('starts every request from fresh module state', async () => {
    for (let i = 0; i < 3; i++) {
      assert.equal(JSON.parse((await request(server.url, '/__test/state')).body).count, 1);
    }
  });
});
