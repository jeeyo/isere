# Plan: a Postgres client for isère apps

> Since this plan was carried out, the client took the API of [postgres.js](https://github.com/porsager/postgres): `lib/pg.js` is now `lib/postgres.js`, imported as `import postgres from 'postgres'` with no `APP_DIRS` and no `{ connect }`. `AGENTS.md` describes it; the steps below are as they were.

isère stores nothing itself. Apps that need data keep it in hosted services, and isère is the client. This is the first of those clients; Redis and S3 follow, one at a time, reusing what this one builds (sockets, HMAC, the CA bundle, parking).

Goal: an app handler can do

```js
import { postgres } from './pg.js'

export default {
  async fetch(request, env) {
    const sql = postgres(env.DATABASE_URL)
    const rows = await sql`select id, name from users where id = ${id}`
    return Response.json(rows)
  },
}
```

against a hosted Postgres (Neon, Supabase, RDS, a LAN server) over TLS, on Linux with both engines and on the FRDM-K64F, with a connection reused across requests.

## What exists, and what is missing

| Exists | Missing |
|---|---|
| `src/fetch.c`: non-blocking connect, mbedTLS handshake, send/receive state machine on the event loop, per-request cancellation (`isere_fetch_cancel_request`, `_cancel_vm`) | Raw TCP and TLS sockets for JS; upgrading a plain connection to TLS mid-stream (Postgres sends `SSLRequest` first) |
| `crypto.subtle`: JWK `importKey`, `verify` (RSA, ECDSA P-256), `digest` (SHA-2) | `importKey('raw')`, HMAC `sign`/`verify`, PBKDF2 `deriveBits`: SCRAM-SHA-256, Postgres' default login since v14, needs them |
| CA certificates from a file (`ISERE_CA_FILE`) on Linux | A CA bundle on boards: HTTPS, and so TLS to any hosted service, fails there today |
| Timers, fetches and WebSockets cancelled when a request responds | A connection that outlives the request that opened it (a pool) |
| Module loaders resolving relative names (`__normalize` in `quickjs/vm.c`, `__resolve` in `jerryscript/vm.c`) | A built-in module specifier, `isere:sockets` |

mbedTLS is configured for TLS 1.2 with a 16 KB input and 4 KB output record buffer (`include/isere_mbedtls_config.h`), so one TLS connection costs about 25 KB of C heap. On the FRDM-K64F (about 85 KB free) that means **one** pooled Postgres connection, plus room for HTTP.

## Decisions

- **Socket API: Workers-shaped, under isère's own name.** `import { connect } from 'isere:sockets'` (only that name: `cloudflare:sockets` is Cloudflare's), returning a `Socket` with `opened`, `closed`, `close()`, `startTls()`, `readable.getReader().read()` and `writable.getWriter().write()`. Only that subset of streams, enough for drivers, not a general `ReadableStream`. A driver that takes `connect` from its caller (rather than importing it) runs on Workers too.
- **Driver in JS, crypto in C.** The wire protocol is parsing bytes and is cheap in JS; PBKDF2 (4096 HMAC-SHA256 iterations, about 650 ms on the FRDM-K64F, measured in step 1) and TLS stay in C behind standard WebCrypto and the socket.
- **Driver ships with isère** as `lib/pg.js`, added to an app with `isere_add_app(<target> APP_DIRS isere/lib app)` and imported as `./pg.js` (top-level `.js` files are modules, not served). Moves to its own repository once the API settles, if ever.
- **Pooling by parking, not a manifest key.** A generic native lets a request hand an idle socket to the runtime under a key, and a later request take it back (step 7). The pool policy lives in `pg.js`. No `bindings` key in `isere.json` yet; on Workers, where parking doesn't exist, the driver connects per request (Hyperdrive's job there).
- **Credentials come from `env`.** `DATABASE_URL` in `ISERE_CONFIG` on Linux. On a board, `env` is `isere.json`, embedded in flash and readable by anyone with the firmware; acceptable for development, and an open question below.

## Driver scope (v1)

In:
- Protocol 3.0 startup (`user`, `database`, `application_name`), `ParameterStatus`, `BackendKeyData`, `ReadyForQuery` with transaction status.
- TLS via `SSLRequest` → `S` → `startTls()`. `sslmode`: `disable`, `require` (certificate always verified, as `fetch` does: effectively `verify-full`). Default `require` unless the host is `localhost`/`127.0.0.1`.
- Auth: SCRAM-SHA-256 (no channel binding, `n,,`; server signature verified), cleartext password only over TLS. Not MD5 (deprecated, and mbedTLS' MD5 is off).
- Queries: extended protocol with the unnamed statement (`Parse`/`Bind`/`Describe`/`Execute`/`Sync`), parameters as text, results as text. A tagged template `` sql`...${x}` `` always becomes parameters, never string concatenation; `sql.query(text, params)` for built strings; `sql.begin(async tx => ...)` for a transaction on one connection.
- Types: `bool`, `int2/int4`, `float4/float8` → numbers; `int8`, `numeric` → strings (option: `int8` as `BigInt`); `json/jsonb` → parsed; `bytea` → `Uint8Array`; `NULL` → `null`; everything else, timestamps included, as text.
- Errors: `ErrorResponse` → an `Error` with `code` (SQLSTATE), `severity`, `detail`, `hint`, `position`; the connection stays usable after `Sync`. Notices ignored (or `console.warn` with an option).
- Limits: a cap on result bytes (default 32 KB on boards, larger on Linux) and rows. Past it the driver keeps reading and discarding until `ReadyForQuery`, then rejects, so the connection stays usable.

Out for v1 (later, if needed): `COPY`, `LISTEN/NOTIFY` (needs a socket with no request, i.e. workers), binary formats, a named-statement cache, pipelining several queries, SCRAM-SHA-256-PLUS, `CancelRequest` (a cancelled request closes its connection instead), direct TLS (`sslnegotiation=direct`, Postgres 17).

## Steps

Each step lands on its own with tests green on Linux with both engines and the FRDM-K64F build passing.

### 1. HMAC and PBKDF2 in `crypto.subtle`

Done on `claude/pg-crypto`. Measured on the FRDM-K64F: 4096 PBKDF2-SHA-256 iterations take ~650 ms, so a fresh Postgres login costs well over a second there with the TLS handshake. That makes parking (step 7) essential on boards. `deriveBits` is capped at 10,000 iterations.

- `include/crypto.h`, `src/crypto.c`: `isere_crypto_hmac(hash, key, data, out)` and `isere_crypto_pbkdf2(hash, password, salt, iterations, out, len)` over mbedTLS (`mbedtls_md_hmac`, `mbedtls_pkcs5_pbkdf2_hmac_ext`); enable `MBEDTLS_PKCS5_C` in `isere_mbedtls_config.h`.
- `src/prelude/crypto.js`: `importKey('raw', bytes, {name: 'HMAC', hash}, ...)` and `{name: 'PBKDF2'}`; `sign`/`verify` for HMAC; `deriveBits({name: 'PBKDF2', hash, salt, iterations}, key, bits)`. Keys get `type: 'secret'`.
- Natives in both `quickjs/vm.c` and `jerryscript/vm.c`.
- Tests: RFC 4231 HMAC-SHA-256/384/512 vectors, PBKDF2-HMAC-SHA-256 vectors (RFC 7914 §11); a wrong key fails `verify`. Measure 4096-iteration `deriveBits` on the board and note it in `AGENTS.md`.

### 2. A shared outbound connection out of `fetch.c`

Done. `isere_outbound_open/start_tls/write/read/close`, one callback for open, sent, readable and error; writes don't copy; `isere_outbound_is_own_port` replaces fetch's for httpd. Timeouts stay with the caller. Every e2e test passes on both engines (valgrind included) and on the FRDM-K64F, TLS tests included; `start_tls` is exercised from step 4.

- Move connect, TLS setup (SNI from the host name, the CA chain, the DRBG) and non-blocking read/write out of `fetch.c` into `src/outbound.c` / `include/outbound.h`, an `isere_outbound_t` with a TLS-upgrade call (`conn` names were taken by the inbound connection metrics). `fetch.c` keeps HTTP framing and uses it.
- No behaviour change: the existing fetch tests (`tests/e2e`) are the check, plus `Server-Timing` `net` unchanged.

### 3. `connect()`: plain TCP sockets

Done. `src/socket.c` over `isere_outbound_t`; natives `socketOpen/Write/Read/Close` and one generic callback (`js_vm_callback`, `isere_engine_callback`) in both engines; `src/prelude/sockets.js` built the first time an app imports `isere:sockets` (a built-in module, `isere_js_builtin_module`). Writes are copied; reads hand over up to `ISERE_SOCKET_READ_CHUNK`; at most `ISERE_SOCKET_MAX` (8, 2 on the FRDM-K64F). A peer's close ends reading and closes the socket; `writer.close()` closes the socket (no half-close in the TCP layer). Tests (`tests/e2e/socket.test.mjs`) pass on both engines, valgrind included. On the board they skip unless `ISERE_TEST_HOST` is an address the board can reach: the bench board is isolated (no route to the test machine), so it is still untested on hardware.

- `src/socket.c`, `include/socket.h`: sockets over `isere_outbound_t`, owned by the request that opened them and cancelled with it (`isere_socket_cancel_request` / `_cancel_vm` next to fetch's in `src/engine.c`), counted against a limit (`ISERE_SOCKET_MAX`, 2 on the FRDM-K64F).
- Back-pressure: C reads only while JS has a `read()` pending or less than a chunk (4 KB) is buffered; writes queue up to a bound and the write promise resolves when sent.
- `src/prelude/sockets.js`, loaded lazily like the other prelude parts; both module loaders resolve `isere:sockets` to it.
- Natives: open, read, write, close, each completing through an engine callback like `js_vm_fetch_done`.
- Known limit, inherited from fetch: `isere_tcp_resolve` blocks the event loop while DNS resolves. Note it; a pool resolves once per connection.
- Tests: a Node echo server in the test harness; partial reads, a large write, the peer closing, the request ending with a socket open (it is closed, the peer sees it), the limit (the next `connect()` rejects).

### 4. TLS sockets and `startTls()`

Done. `secureTransport: "on"` does TLS from the first byte; `"starttls"` stays plain until `socket.startTls({ expectedServerHostname })`, which returns a new socket over the same connection (`isere_socket_start_tls` over `isere_outbound_start_tls`) whose `opened` resolves once the certificate is verified for that name; the old socket, its reader and writer reject from then on, and its `close()` leaves the connection to the new one. Tests (`tests/e2e/socket.test.mjs`, a throwaway CA from `tests/e2e/lib/tls.mjs` trusted through `ISERE_CA_FILE`): TLS from the start, a STARTTLS upgrade, a certificate for another name, and misuse; they pass on both engines, valgrind included. Untested on the board for the same reason as step 3, and boards have no CA bundle yet (step 8).

- `secureTransport: 'on'` (TLS from the start) and `'starttls'` with `socket.startTls()` returning a new `Socket` over the same connection, as in Workers.
- Tests: `openssl s_server` with a test CA generated in the test run (`ISERE_CA_FILE` pointing at it); a wrong host name and an unknown CA fail with a clear error.

### 5. `lib/pg.js` over plain TCP

Done. `lib/pg.js` (driver scope above, minus TLS; it takes `connect` from its caller), `examples/postgres` (`APP_DIRS ${ISERE_PATH}/lib app`; `GET /`, and `POST /query` for the tests), `tests/postgres` with a throwaway Postgres (`initdb` with SCRAM for TCP, run as `postgres` when root) driven by `tools/linux.sh` after the e2e suite; Postgres added to `tools/linux.Dockerfile` and CI's packages. 8 tests pass on both engines. Resident on JerryScript: 24.6 KB for the example's `index.js` with `pg.js` and the sockets part (over the 15 KB target for `pg.js`; to slim later). Not yet on the board, which can't reach a Postgres.

- Everything in "Driver scope" except TLS. Written for JerryScript (no `?.`/`??`).
- `examples/postgres`: an app with a few endpoints that exercise queries, types, errors, transactions and limits, built in CI like the other examples.
- CI: a `postgres:17` service container (SCRAM is its default), `sslmode=disable`. Tests in `node:test` against the example, on both engines.
- Measure: `pg.js`'s resident JS heap (`/__metrics`, route `*`) on JerryScript; target under 15 KB.

### 6. Postgres over TLS

Done. `sslmode` from the URL (`disable`; `require`, `verify-ca` and `verify-full` all verify fully; default `require` except for localhost) and `SSLRequest` then `startTls()`, refusing bytes that arrive before the handshake. `tests/postgres` adds a Postgres with `ssl=on` and the test CA (`tests/e2e/lib/tls.mjs`): TLS in use (`pg_stat_ssl`), `disable` staying plain, `require` against a server without TLS, and an untrusted certificate. 12 tests pass on both engines. Not done: the manual Neon and Supabase checks, which need accounts.

- `SSLRequest` and `startTls()` in `pg.js`; `sslmode=require` by default.
- CI: the Postgres container with `ssl=on`, using a server certificate signed by a test CA, and `ISERE_CA_FILE` set to it.
- Manual: Neon (needs SNI, which `outbound.c` sends) and Supabase from the Linux build.

### 7. Parking: connections that outlive a request

Done, as `park(socket, key, { idleMs })` and `unpark(key)` exported from `isere:sockets` (not `isere.park`). `src/socket.c`: a parked socket has no request or engine instance, so neither's end closes it; any data or close from the peer, the idle timer, or another socket parked under its key closes it. It also stopped a latent loss: data that became readable with no read waiting was read and dropped. `pg.js` parks on `sql.end()` when idle (status `I`) and outside a transaction, keyed by its URL; a parked connection that fails its first statement without the server answering is replaced and the statement sent again once. Tests: park/unpark, idle timeout and peer close (sockets); the same backend for consecutive requests, none with parking off, and a terminated backend replaced (Postgres). Both engines green. Not tested: surviving an engine replacement after out-of-memory (the code path: a parked socket's vm is NULL, so `isere_socket_cancel_vm` passes it by).

- Natives `isere.park(key, socket)` and `isere.unpark(key)`. While parked, a socket belongs to the runtime: not cancelled with any request, closed if the peer sends anything or closes, or after an idle timeout (default 5 minutes). While taken, it belongs to the taking request again and is closed if that request ends with it still open.
- Parked sockets survive the engine instance being replaced after an out-of-memory error, so `pg.js` parks only a connection that is idle (`ReadyForQuery` with status `I`) and re-learns per-connection state it needs (server version, `client_encoding`) cheaply, or keeps none.
- `pg.js`: a pool of size `max` (default 1 on boards) keyed by the connection string; take on query, park on finish, close on error. Without `isere.park` (on Workers) it connects per request.
- Tests: two requests in a row use the same backend (`select pg_backend_pid()`); a request that throws mid-transaction does not return its connection; the server restarting is survived (the next request reconnects); the idle timeout closes a parked socket.

### 8. The board

Done. `isere_add_app(<target> ... CA_FILE roots.pem)` embeds PEM certificates in flash; TLS uses them unless `ISERE_CA_FILE` names a file (Linux), and without either the system bundle. Tested on the FRDM-K64F against a PostgreSQL 18 on the same LAN with `tests/postgres/remote.test.mjs`, 6/6. What it took:

- That server accepts only TLS 1.3, so mbedTLS now does TLS 1.3 too (through PSA crypto, its randomness from isère's CTR_DRBG): 28.9 KB of flash, 664 B of static RAM.
- Its certificate names other hosts than the address it is reached at, so `sslmode=verify-ca` now verifies the chain without the name (an mbedTLS verify callback drops only the name mismatch, so SNI is still sent); `startTls({ checkHostname: false })` in `isere:sockets`. `require` and `verify-full` still check the name.
- A TLS connection was never parked: `startTls()` resolving the plain socket's `closed` marked the connection closed. Fixed, with a Linux test that parks a TLS connection.
- `pg.js` wrote and read messages with a typed array or `DataView` per field; one buffer and byte arithmetic took a statement from 45 to 28 ms on the board.
- Measurements are in `BENCHMARK.md` (Postgres). Max fragment length: not usable, since mbedTLS' TLS 1.3 client offers only `record_size_limit`, which OpenSSL doesn't implement.
- Not done: a hosted Postgres (needs an account); the CA bundle for one (e.g. ISRG Root X1) is the same `CA_FILE`.

- Embed CA certificates: `isere_add_app(<target> ... CA_FILE roots.pem)` puts a PEM bundle in flash and TLS uses it in place of a file. Document which roots the common hosts need (e.g. ISRG Root X1, Amazon Root CA 1).
- FRDM-K64F against a LAN Postgres (plain, then TLS), then a hosted one. Record: TLS handshake ms, SCRAM ms, a one-row query ms with a parked connection, `pg.js` resident heap, `heap_min_free` with the connection open during a load test.
- Try mbedTLS' max fragment length to cut the 16 KB input buffer; keep it only if the target servers honour it.

### 9. Documentation and the template

- `AGENTS.md`: `connect()` from `isere:sockets`, HMAC/PBKDF2 under `crypto.subtle`, a "Databases" section with `pg.js`, limits (sockets per board, TLS memory, result cap), and what costs what on the board.
- `jeeyo/isere-hello-world`: the same `AGENTS.md`, and `APP_DIRS isere/lib app` if the template should have the drivers available.

## Open questions

- Secrets on boards: `env` lives in flash and in the firmware image. A separate config region written at provisioning, or fetched at boot over the LAN?
- Should `pg.js` expose the same API as Neon's serverless driver or postgres.js closely enough that app code moves between them?
- Is one pooled connection on the FRDM-K64F enough for the apps in mind, or does this push the next board choice toward more RAM?
