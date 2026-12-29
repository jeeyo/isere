// crypto.subtle HMAC (sign, verify) and PBKDF2 (deriveBits), checked against Node's own crypto.
import { describe, it, before, after } from 'node:test';
import assert from 'node:assert/strict';
import { createHmac, pbkdf2Sync, randomBytes } from 'node:crypto';

import { startServer } from './lib/target.mjs';
import { request } from './lib/http.mjs';

const hex = (b) => Buffer.from(b).toString('hex');
const nodeHash = (h) => h.replace('-', '').toLowerCase();

describe('crypto.subtle HMAC and PBKDF2', () => {
  let server;
  before(async () => { server = await startServer(); });
  after(async () => { await server.stop(); });

  async function subtle(c) {
    const res = await request(server.url, '/__test/subtle', {
      method: 'POST',
      headers: { 'content-type': 'application/json' },
      body: JSON.stringify(c),
    });
    assert.equal(res.status, 200, res.body);
    return JSON.parse(res.body);
  }

  it('HMAC-SHA-256 matches RFC 4231 test case 2', async () => {
    const got = await subtle({ op: 'sign', hash: 'SHA-256', key: hex('Jefe'), data: hex('what do ya want for nothing?') });
    assert.equal(got.result, '5bdcc146bf60754e6a042426089575c75a003f089d2739839dec58b964ec3843');
  });

  for (const hash of ['SHA-256', 'SHA-384', 'SHA-512']) {
    it(`HMAC-${hash} matches Node for short, block-sized and long keys and empty data`, async () => {
      for (const [keyLen, dataLen] of [[1, 0], [32, 13], [128, 300], [200, 1]]) {
        const key = randomBytes(keyLen), data = randomBytes(dataLen);
        const got = await subtle({ op: 'sign', hash, key: hex(key), data: hex(data) });
        assert.equal(got.result, createHmac(nodeHash(hash), key).update(data).digest('hex'), `key ${keyLen}, data ${dataLen}`);
      }
    });
  }

  it('HMAC verify accepts the right signature and rejects others', async () => {
    const key = randomBytes(32), data = randomBytes(40);
    const mac = createHmac('sha256', key).update(data).digest();
    assert.equal((await subtle({ op: 'verify', hash: 'SHA-256', key: hex(key), data: hex(data), signature: hex(mac) })).result, true);
    mac[5] ^= 1;
    assert.equal((await subtle({ op: 'verify', hash: 'SHA-256', key: hex(key), data: hex(data), signature: hex(mac) })).result, false);
    assert.equal((await subtle({ op: 'verify', hash: 'SHA-256', key: hex(key), data: hex(data), signature: hex(mac.subarray(0, 31)) })).result, false);
  });

  it('an HMAC key reports itself as a secret key', async () => {
    const got = await subtle({ op: 'key', hash: 'SHA-256', key: hex(randomBytes(20)) });
    assert.deepEqual(got.result, {
      type: 'secret', algorithm: { name: 'HMAC', hash: { name: 'SHA-256' }, length: 160 }, extractable: true, usages: ['sign'],
    });
  });

  it('PBKDF2 matches Node, at the iteration count Postgres uses', async () => {
    for (const [hash, iterations, bits] of [['SHA-256', 1, 256], ['SHA-256', 4096, 256], ['SHA-512', 2, 512], ['SHA-256', 3, 40 * 8]]) {
      const password = randomBytes(12), salt = randomBytes(16);
      const got = await subtle({ op: 'pbkdf2', hash, password: hex(password), salt: hex(salt), iterations, bits });
      assert.equal(got.result, hex(pbkdf2Sync(password, salt, iterations, bits / 8, nodeHash(hash))), `${hash} x${iterations}`);
    }
  });

  it('PBKDF2 takes an empty password, as SCRAM allows', async () => {
    const salt = randomBytes(16);
    const got = await subtle({ op: 'pbkdf2', hash: 'SHA-256', password: '', salt: hex(salt), iterations: 2, bits: 256 });
    assert.equal(got.result, hex(pbkdf2Sync('', salt, 2, 32, 'sha256')));
  });

  it('rejects what WebCrypto rejects', async () => {
    const pb = { op: 'pbkdf2', hash: 'SHA-256', password: '00', salt: '00', iterations: 1, bits: 256 };
    assert.equal((await subtle({ ...pb, extractable: true })).error, 'SyntaxError');
    assert.equal((await subtle({ ...pb, iterations: 0 })).error, 'OperationError');
    assert.equal((await subtle({ ...pb, bits: 12 })).error, 'OperationError');
    assert.equal((await subtle({ ...pb, iterations: 10001 })).error, 'NotSupportedError');
    assert.equal((await subtle({ ...pb, usages: ['sign'] })).error, 'InvalidAccessError');
    assert.equal((await subtle({ op: 'sign', hash: 'SHA-256', key: '00', data: '', usages: ['verify'] })).error, 'InvalidAccessError');
    assert.equal((await subtle({ op: 'sign', hash: 'SHA-1', key: '00', data: '' })).error, 'NotSupportedError');
    assert.equal((await subtle({ op: 'sign', hash: 'SHA-256', key: '', data: '' })).error, 'DataError');
  });
});
