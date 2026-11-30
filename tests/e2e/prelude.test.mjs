// What the prelude builds for a handler: the request (headers, body), URL, and
// Uint8Array.fromBase64 / toBase64 / fromHex / toHex. Checked against Node's own.
import { describe, it, before, after } from 'node:test';
import assert from 'node:assert/strict';
import { randomBytes } from 'node:crypto';

import { startServer } from './lib/target.mjs';
import { request, rawRequest } from './lib/http.mjs';

describe('the prelude', () => {
  let server;
  before(async () => { server = await startServer(); });
  after(async () => { await server.stop(); });

  async function bytes(c) {
    const res = await request(server.url, '/__test/subtle', {
      method: 'POST', headers: { 'content-type': 'application/json' }, body: JSON.stringify(c),
    });
    assert.equal(res.status, 200, res.body);
    return JSON.parse(res.body);
  }

  describe('the request', () => {
    it('merges repeated headers in order and lower-cases their names', async () => {
      const payload = 'GET /__test/echo HTTP/1.1\r\nHost: x\r\nX-Dup: a\r\nUser-Agent: t\r\nx-DUP: b\r\nX-dup: c\r\nConnection: close\r\n\r\n';
      const [res] = (await rawRequest(server.url, payload)).responses;
      assert.equal(res.status, 200);
      const got = JSON.parse(res.body.toString('utf8'));
      assert.equal(got.headers['x-dup'], 'a, b, c');
      assert.equal(got.headers['user-agent'], 't');
      assert.deepEqual(Object.keys(got.headers), ['host', 'x-dup', 'user-agent', 'connection']);
    });

    it('gives arrayBuffer() a binary body unchanged', async () => {
      const body = Buffer.alloc(256);
      for (let i = 0; i < 256; i++) body[i] = i;
      const res = await request(server.url, '/__test/echo?as=bytes', { method: 'POST', body });
      assert.equal(res.status, 200);
      assert.deepEqual(res.raw, body);
    });

    it('decodes text() as UTF-8, with U+FFFD for invalid bytes', async () => {
      const res = await request(server.url, '/__test/echo', {
        method: 'POST', body: Buffer.concat([Buffer.from('é€ '), Buffer.from([0xff]), Buffer.from(' ok')]),
      });
      assert.equal(JSON.parse(res.body).body, 'é€ \ufffd ok');
    });

    it('parses json() and gives an empty POST an empty body', async () => {
      const res = await request(server.url, '/__test/echo?as=json', { method: 'POST', body: '{"a":[1,2]}' });
      assert.deepEqual(JSON.parse(res.body).parsed, { a: [1, 2] });
      const empty = await request(server.url, '/__test/echo', { method: 'POST' });
      assert.equal(JSON.parse(empty.body).body, '');
    });
  });

  describe('URL', () => {
    async function url(u, base) {
      const q = '?u=' + encodeURIComponent(u) + (base === undefined ? '' : '&base=' + encodeURIComponent(base));
      return JSON.parse((await request(server.url, '/__test/url' + q)).body);
    }

    it('splits an absolute URL as the WHATWG parser does for the parts it has', async () => {
      const u = 'HTTP://example.com:8080/a/b?a=1&b=2#frag';
      const got = await url(u);
      const want = new URL(u);
      for (const k of ['protocol', 'host', 'hostname', 'port', 'pathname', 'hash', 'origin']) assert.equal(got[k], want[k], k);
      assert.equal(got.before, '1');
      assert.equal(got.search, '?a=changed');
      assert.equal(got.after, 'changed', 'searchParams follows search');
      assert.equal(got.href, 'http://example.com:8080/a/b?a=changed#frag');
      assert.equal(got.string, got.href);
      assert.equal(got.json, JSON.stringify(got.href));
    });

    it('defaults the path to / and leaves a bare ? out of search', async () => {
      const got = await url('http://h?');
      assert.equal(got.pathname, '/');
      assert.equal(got.search, '?a=changed');
      assert.equal(got.port, '');
      assert.equal(got.hostname, 'h');
    });

    it('resolves against a base and rejects what is not a URL', async () => {
      assert.equal((await url('/x?y=1', 'http://h:1/a/b')).href, 'http://h:1/x?a=changed');
      assert.equal((await url('c', 'http://h/a/b')).pathname, '/a/c');
      assert.equal((await url('not a url')).error, 'TypeError');
      assert.equal((await url('http:/one-slash')).error, 'TypeError');
      assert.equal((await url('1http://h/')).error, 'TypeError');
    });
  });

  describe('Uint8Array base64 and hex', () => {
    it('round-trips random bytes like Node, in both alphabets, with and without padding', async () => {
      for (const n of [0, 1, 2, 3, 4, 5, 31, 32, 33, 256]) {
        const b = randomBytes(n);
        assert.equal((await bytes({ op: 'toHex', input: b.toString('hex') })).result, b.toString('hex'));
        assert.equal((await bytes({ op: 'toBase64', input: b.toString('hex') })).result, b.toString('base64'));
        assert.equal((await bytes({ op: 'toBase64', input: b.toString('hex'), options: { alphabet: 'base64url', omitPadding: true } })).result, b.toString('base64url'));
        assert.equal((await bytes({ op: 'fromBase64', input: b.toString('base64') })).result, b.toString('hex'));
        assert.equal((await bytes({ op: 'fromBase64', input: b.toString('base64url'), options: { alphabet: 'base64url' } })).result, b.toString('hex'));
      }
    });

    it('decodes the way the proposal says', async () => {
      const from = async (input, options) => bytes({ op: 'fromBase64', input, options });
      assert.equal((await from(' Zm 9v\nYg== ')).result, '666f6f62', 'whitespace is skipped');
      assert.equal((await from('Zm9vYg')).result, '666f6f62', 'loose: no padding needed');
      assert.equal((await from('Zm9vYg', { lastChunkHandling: 'stop-before-partial' })).result, '666f6f');
      assert.equal((await from('Zm9vYg==', { lastChunkHandling: 'strict' })).result, '666f6f62');
      assert.equal((await from('Zm9vYh==')).result, '666f6f62', 'loose ignores the extra bits');
      for (const [input, options] of [
        ['Zm9vYg', { lastChunkHandling: 'strict' }],
        ['Zm9vYh==', { lastChunkHandling: 'strict' }],
        ['Z'], ['Zm9vY'], ['Zm9vYg='], ['Zm9vYg==x'], ['Zm=9'], ['a-b_'], ['a+b/', { alphabet: 'base64url' }],
      ]) {
        assert.equal((await from(input, options)).error, 'SyntaxError', JSON.stringify(input));
      }
    });

    it('leaves atob and btoa in place', async () => {
      assert.deepEqual((await bytes({ op: 'atob', input: 'aGk=' })).result, ['aGk=', 'function', 'function']);
    });

    it('rejects bad hex and the wrong receiver', async () => {
      assert.equal((await bytes({ op: 'fromHex', input: 'ABcd09' })).result, 'abcd09');
      assert.equal((await bytes({ op: 'fromHex', input: 'abc' })).error, 'SyntaxError');
      assert.equal((await bytes({ op: 'fromHex', input: 'zz' })).error, 'SyntaxError');
      assert.equal((await bytes({ op: 'wrongThis' })).error, 'TypeError');
      assert.equal((await bytes({ op: 'fromBase64', input: 'AA', options: { alphabet: 'nope' } })).error, 'TypeError');
    });
  });
});
