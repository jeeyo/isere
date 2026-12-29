// crypto.subtle (importKey, sign, verify, digest, deriveBits) and getRandomValues, part of isère's prelude, compiled the first time a handler touches it.
// See src/prelude.js: `g` is the global object, `native` the engine's natives,
// `shared` helpers from the core prelude.
(function (g, native, shared) {
  'use strict';

  var toBytes = shared.toBytes;
  var DOMException = shared.DOMException;

  // ----------------------------------------------------------------- crypto

  var keyData = new WeakMap();

  function CryptoKey() { throw new TypeError('Illegal constructor'); }

  function makeKey(algorithm, extractable, usages, data, type) {
    var key = Object.create(CryptoKey.prototype);
    key.type = type || 'public';
    key.algorithm = algorithm;
    key.extractable = !!extractable;
    key.usages = usages || [];
    keyData.set(key, data);
    return key;
  }

  function hashName(hash) {
    var name = String(typeof hash === 'object' && hash !== null ? hash.name : hash).toUpperCase();
    if (name !== 'SHA-256' && name !== 'SHA-384' && name !== 'SHA-512') {
      throw DOMException('unsupported hash ' + name, 'NotSupportedError');
    }
    return name;
  }

  function algorithmName(algorithm) {
    return String(typeof algorithm === 'string' ? algorithm : algorithm.name).toUpperCase();
  }

  // deriveBits runs PBKDF2 in C, on the event loop, where the handler deadline can't
  // interrupt it: 4096 SHA-256 iterations (Postgres' SCRAM default) take ~650 ms on the
  // FRDM-K64F, so this many take ~1.6 s. The same everywhere, so Linux tests what a board does.
  var MAX_ITERATIONS = 10000;

  function usable(key, usage) {
    var k = keyData.get(key);
    if (!k) throw new TypeError('not a CryptoKey');
    if (key.usages.indexOf(usage) < 0) throw DOMException('key cannot be used to ' + usage, 'InvalidAccessError');
    return k;
  }

  function copy(data) {
    var bytes = toBytes(data);
    var out = new Uint8Array(bytes.length);
    out.set(bytes);
    return out;
  }

  function toArrayBuffer(bytes) {
    return bytes.buffer.slice(bytes.byteOffset, bytes.byteOffset + bytes.byteLength);
  }

  // HMAC and PBKDF2 keys: raw secret bytes
  function importRaw(data, algorithm, extractable, usages) {
    var name = algorithmName(algorithm);
    var bytes = copy(data);
    if (name === 'HMAC') {
      var hash = hashName(algorithm.hash);
      if (algorithm.length !== undefined && algorithm.length !== bytes.length * 8) {
        throw DOMException('HMAC key length does not match its data', 'DataError');
      }
      if (bytes.length === 0) throw DOMException('empty HMAC key', 'DataError');
      return makeKey({ name: 'HMAC', hash: { name: hash }, length: bytes.length * 8 },
        extractable, usages, { kind: 'HMAC', hash: hash, bytes: bytes }, 'secret');
    }
    if (name === 'PBKDF2') {
      if (extractable) throw DOMException('PBKDF2 keys cannot be extractable', 'SyntaxError');
      return makeKey({ name: 'PBKDF2' }, false, usages, { kind: 'PBKDF2', bytes: bytes }, 'secret');
    }
    throw DOMException('raw keys are supported for HMAC and PBKDF2, not ' + name, 'NotSupportedError');
  }

  // compares without stopping at the first difference
  function sameBytes(a, b) {
    if (a.length !== b.length) return false;
    var d = 0;
    for (var i = 0; i < a.length; i++) d |= a[i] ^ b[i];
    return d === 0;
  }

  var subtle = {
    importKey: function (format, jwk, algorithm, extractable, usages) {
      return new Promise(function (resolve) {
        if (format === 'raw') {
          resolve(importRaw(jwk, algorithm, extractable, usages));
          return;
        }
        if (format !== 'jwk') throw DOMException('only jwk and raw keys are supported', 'NotSupportedError');
        var name = algorithmName(algorithm);
        if (name === 'RSASSA-PKCS1-V1_5') {
          if (jwk.kty !== 'RSA' || typeof jwk.n !== 'string' || typeof jwk.e !== 'string') {
            throw DOMException('not an RSA public key', 'DataError');
          }
          resolve(makeKey({ name: 'RSASSA-PKCS1-v1_5', hash: { name: hashName(algorithm.hash) } },
            extractable, usages, { kind: 'RSA', a: jwk.n, b: jwk.e }));
        } else if (name === 'ECDSA') {
          if (algorithm.namedCurve !== 'P-256' || jwk.kty !== 'EC' || jwk.crv !== 'P-256' ||
              typeof jwk.x !== 'string' || typeof jwk.y !== 'string') {
            throw DOMException('not a P-256 public key', 'DataError');
          }
          resolve(makeKey({ name: 'ECDSA', namedCurve: 'P-256' }, extractable, usages,
            { kind: 'EC', a: jwk.x, b: jwk.y }));
        } else {
          throw DOMException('unsupported algorithm ' + name, 'NotSupportedError');
        }
      });
    },

    verify: function (algorithm, key, signature, data) {
      return new Promise(function (resolve) {
        var k = keyData.get(key);
        if (!k) throw new TypeError('not a CryptoKey');
        var name = algorithmName(algorithm);
        if (name === 'HMAC' && k.kind === 'HMAC') {
          usable(key, 'verify');
          resolve(sameBytes(native.hmac(k.hash, k.bytes, toBytes(data)), toBytes(signature)));
          return;
        }
        var hash;
        if (name === 'RSASSA-PKCS1-V1_5' && k.kind === 'RSA') hash = key.algorithm.hash.name;
        else if (name === 'ECDSA' && k.kind === 'EC') hash = hashName(algorithm.hash);
        else throw DOMException('key does not match ' + name, 'InvalidAccessError');
        resolve(native.verify(k.kind, hash, k.a, k.b, toBytes(signature), toBytes(data)));
      });
    },

    sign: function (algorithm, key, data) {
      return new Promise(function (resolve) {
        var k = usable(key, 'sign');
        if (algorithmName(algorithm) !== 'HMAC' || k.kind !== 'HMAC') {
          throw DOMException('only HMAC keys can sign', 'InvalidAccessError');
        }
        resolve(toArrayBuffer(native.hmac(k.hash, k.bytes, toBytes(data))));
      });
    },

    deriveBits: function (algorithm, key, length) {
      return new Promise(function (resolve) {
        var k = usable(key, 'deriveBits');
        if (algorithmName(algorithm) !== 'PBKDF2' || k.kind !== 'PBKDF2') {
          throw DOMException('only PBKDF2 keys can derive bits', 'InvalidAccessError');
        }
        var iterations = algorithm.iterations;
        if (typeof iterations !== 'number' || iterations < 1 || iterations !== Math.floor(iterations)) {
          throw DOMException('iterations must be a positive integer', 'OperationError');
        }
        if (iterations > MAX_ITERATIONS) {
          throw DOMException('more than ' + MAX_ITERATIONS + ' iterations', 'NotSupportedError');
        }
        if (typeof length !== 'number' || length <= 0 || length % 8 !== 0 || length > 65536 * 8) {
          throw DOMException('length must be a positive multiple of 8', 'OperationError');
        }
        if (algorithm.salt === undefined || algorithm.salt === null) throw new TypeError('PBKDF2 needs a salt');
        resolve(toArrayBuffer(native.pbkdf2(hashName(algorithm.hash), k.bytes, toBytes(algorithm.salt),
          iterations, length / 8)));
      });
    },

    digest: function (algorithm, data) {
      return new Promise(function (resolve) {
        var bytes = native.digest(hashName(algorithm), toBytes(data));
        resolve(bytes.buffer.slice(bytes.byteOffset, bytes.byteOffset + bytes.byteLength));
      });
    },
  };

  var crypto = {
    subtle: subtle,
    getRandomValues: function (array) {
      native.randomFill(toBytes(array));
      return array;
    },
  };

  return { crypto: crypto, CryptoKey: CryptoKey };
})
