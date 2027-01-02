# Developing an isère app

How every [isère](https://github.com/jeeyo/isere) app works: HTTP endpoints written in JavaScript, embedded into firmware for a microcontroller board or into a Linux binary. isère is the runtime (FreeRTOS, a JS engine, an HTTP server). An app repository (start from [`jeeyo/isere-hello-world`](https://github.com/jeeyo/isere-hello-world)) installs isère from npm, and has this file at `node_modules/@jeeyo/isere/AGENTS.md`; the app's own `AGENTS.md` says what that app is and does, and leaves the rest to this file.

Change the app, not isère: an isère change belongs in isère's own repository, after which the app updates to a version that has it. An app keeps nothing of isère's in its repository: no copies of its build files, toolchain setup or guides, only links to them. (Working on isère itself? `README.md`, `tools/README.md` and `PORTING.md` here are for that; this file is about apps.)

## Layout

```
CMakeLists.txt        include(node_modules/@jeeyo/isere/cmake/isere_import.cmake) → project() → isere_init() → isere_add_app(<target> APP_DIRS app)
isere.json            the app's name, description, version, env, crons and nodes
jsconfig.json         types for the editor, from isère
package.json          the isère version; package-lock.json pins it
app/index.js          the handler: every request that isn't a file in app/
app/*.js              other modules index.js imports, by file name
app/<anything else>   served as it is at its path (an index.html at its directory too), and readable with isere.asset()
AGENTS.md             what this app is: its endpoints, files, config and tests; points here for the rest
CLAUDE.md             @AGENTS.md and @node_modules/@jeeyo/isere/AGENTS.md, so Claude reads both
.github/              CI, which builds with isère's build-app action, and Dependabot, which proposes isère updates
node_modules/@jeeyo/isere/   isère (ignored by git); its examples/jwks is a larger example (JWT verification)
```

`isere_add_app(<target> APP_DIRS dir1 dir2 ...)` embeds every file of each directory into the firmware at build time, as C arrays in flash. Nothing is read from a file system at run time. With several directories, later ones are laid over earlier ones: a file of the same name replaces the earlier one.

## isere.json

At the repository root, next to `CMakeLists.txt` (not in `app/`, where every file is served). `isere_add_app` reads it from the directory of the `CMakeLists.txt` that calls it, or from `MANIFEST <file>`. It is optional, and so is every key:

```json
{
  "name": "hello-world",
  "description": "A starting point for an isère app",
  "version": "0.1.0",
  "env": { "greeting": "hello" },
  "triggers": { "crons": ["*/5 * * * *"] }
}
```

- **`env`** reaches the handler as its `env` argument. On the Linux build, the `ISERE_CONFIG` environment variable (JSON) is merged over it.
- **`name`** (default: the CMake target) and **`version`** (the app's own, in any scheme) are reported at `GET /__version` and in the boot log. They may only use letters, digits and `. _ - @ /` (name) or `. + _ -` (version).
- **`description`** is embedded, for whoever reads the firmware.
- **`triggers.crons`** says when to call the handler's `scheduled()`; see [Crons](#crons).
- **`nodes`** lists the devices that share the crons; see [Crons on several devices](#crons-on-several-devices).
- Any other key fails the build, so a typo doesn't go unnoticed.

## What each file in app/ is

There is no routing table. What a file does follows from where it is:

- **`index.js`** (required) handles every request except isère's own endpoints and the app's other files. It branches on the path itself:

  ```js
  import { admin } from './admin.js'

  export default {
    async fetch(request, env, ctx) {
      const { pathname } = new URL(request.url)
      if (pathname === '/') return new Response('hello\n')
      if (pathname === '/admin') return admin(request, env)   // a function from another module
      return new Response('not found\n', { status: 404 })
    },
  }
  ```
- **Other `*.js` files at the top** are modules, imported by file name (`./jwt.js`). They are not served. `.js` files in subdirectories are static files (for a browser).
- **Every other file** is served as it is at its path (`app/logo.svg` at `/logo.svg`, `app/.well-known/jwks.json` at `/.well-known/jwks.json`) from flash, without touching JS, with a content type from its extension (text as UTF-8). An `index.html` is served at its directory too: `app/index.html` at `/`, `app/docs/index.html` at `/docs/`, and then `index.js` never sees those paths. Only `GET` and `HEAD`; other methods answer 405. Paths match exactly, without the query. The same file can be read from JS with `isere.asset()`; see [Data in flash](#data-in-flash-assets).
- **Names starting with `.`** are left out (`.gitignore`, `.DS_Store`), except `.well-known/`.
- isère's own endpoints are always there: `GET /__version` (`name` and `version` from `isere.json`, the `build` ID and the `engine`) and `GET /__metrics`. Don't use these paths.

## Handlers

`index.js` exports a Workers-style handler: a Request in, a Response (or a Promise of one) out.

```js
export default {
  async fetch(request, env, ctx) {
    const url = new URL(request.url)              // http://<Host header><path>?<query>
    const name = url.searchParams.get('name') || 'world'
    return new Response(`hello, ${name}\n`, { headers: { 'content-type': 'text/plain' } })
  },
}
```

- A handler may also return a plain string (200, `text/plain`). Anything else (an object, `undefined`) answers 500.
- `Response.json(data, init)`, `request.text()`, `request.json()`, `request.arrayBuffer()` work. Bodies can be strings, `ArrayBuffer`s or typed arrays.
- Redirects are ordinary responses: `new Response(null, { status: 302, headers: { location: target } })`.
- A thrown error or a rejected promise answers **500**; a handler that hasn't answered after **5 s** gets **504**, and a busy loop is interrupted at that deadline. `-DISERE_HANDLER_TIMEOUT_MS=<ms>` builds with another.
- Modules import each other with relative names: `import { verify } from './jwt.js'`. Module-level state (caches, counters) persists across requests; it is lost if the engine instance is replaced after an out-of-memory error.
- **Work ends with the response.** When a handler responds, isère cancels that request's pending timers and `fetch`es and closes its sockets. `ctx.waitUntil(promise)` does not extend a request (only a [cron's run](#crons) waits for it), so finish everything before responding.

## Crons

`triggers.crons` in `isere.json` lists when to run the handler's `scheduled()`, as [on Workers](https://developers.cloudflare.com/workers/configuration/cron-triggers/):

```js
export default {
  async fetch(request, env, ctx) { ... },
  async scheduled(controller, env, ctx) {
    if (controller.cron === '0 0 * * *') await cleanUp(env)   // the expression as isere.json has it
    else await poll(env, controller.scheduledTime)            // when it was due, in ms since 1970
  },
}
```

- **Syntax:** minute, hour, day of the month, month and weekday, in **UTC**. Each is `*` or a list of values, ranges and steps (`5`, `1-5`, `*/10`, `8-18/2`), and months and weekdays also go by name (`JAN`, `MON-FRI`). **Weekdays count from 1, Sunday, to 7**, unlike most crons. `L` is the month's last day (`L-3` three before it), `15W` the nearest day from Monday to Friday, `FRIL` the month's last Friday and `MON#1` its first Monday. With both a day and a weekday, either will do. A mistake stops the build. At most 32 crons.
- **A run is over** when what `scheduled()` returned and everything given to `ctx.waitUntil()` have settled. Then its timers, `fetch`es and sockets are cancelled, as after a response. What it returns is ignored.
- **Limits:** 60 s for a run. Each stretch without an `await` has the 5 s of a request, because runs share the engine with requests: a busy loop holds up both.
- **A scheduled slot is attempted at most once.** A run that throws or rejects is logged and counted under `crons` in `/__metrics`. On a single device the schedule is tracked in memory while it runs. A backward clock correction during the same boot does not replay slots. On reboot the scheduler starts with the next minute on its clock.
- **A cron never overlaps itself on one device.** A run that is due while the last is still going waits, and of several only the latest waits. Different crons can run at the same time.
- **Missed runs are not made up for:** those due while the device was off, or before its clock was set ([several devices](#crons-on-several-devices) do make up for them). A board sets its clock by SNTP, so without it no cron runs.
- **To try one** without waiting: run the Linux build with `ISERE_TEST_SCHEDULED=1` and `curl 'http://127.0.0.1:8080/__scheduled?cron=*/5+*+*+*+*'` (`&time=<ms>` for another `scheduledTime`). It answers 202 as the run starts or is queued behind a run of the same cron.

### Crons on several devices

With `nodes`, several devices share the crons: they agree among themselves which of them runs each, and carry on when some are down. No database or other server is involved.

```json
{
  "triggers": { "crons": ["*/5 * * * *", "0 0 * * *"] },
  "nodes": ["192.0.2.11", "192.0.2.12", "192.0.2.13"]
}
```

- **All devices get the same build.** Each finds itself in the list by its IPv4 address, so a board needs a fixed one (a DHCP reservation, say). They talk to each other on TCP port 7171, or the one in the list (`192.0.2.11:7000`). Two to seven devices; three can do without one, five without two, two without none, so use an odd number.
- **They need a key they share**, by which they know each other: `openssl rand -hex 32`, given to every build as `-DISERE_NODES_KEY=<key>` or in the environment. Not in `isere.json`, which is usually public. Without it the build stops. It proves who sent a message but doesn't hide it, and whoever can read a device's flash or binary can read the key.
- **The leader commits a claim before calling the handler.** The cron expression and scheduled UTC minute identify the slot. Once claimed, the slot stays consumed even if the leader fails before calling `scheduled()` or the handler fails partway through. Later slots can still run.
- **When the leader fails, another can take over once it wins an election.** It makes up unclaimed runs up to five minutes late one by one, and of older ones only the latest.
- **Every claim needs a majority.** HTTP works on each device even without a majority. `nodes` in `/__metrics` says what a device sees: the leader, and how many it is `in_touch` with, itself included.
- **The devices save claims**, on Linux in `ISERE_STORAGE_DIR` and on a board in flash. The build warns when the schedule would wear out the flash within five years. Changing the members creates a fresh cluster, while reordering the list preserves it. At-most-once applies within one cluster while its committed state is recoverable.
- **Every device needs the time**, and takes part once its clock is set. For a new claim, a majority must report clocks within one minute of the leader's clock and have reached the slot's minute. If a majority advances together and then corrects its clock, previously consumed minutes still stay consumed.
- **First start** needs every configured device online at once so they can save the same list of founding storage IDs. A replacement with empty storage waits to hear from every peer, then catches up before it votes. The other devices keep running crons if they still have a voting majority. `nodes.voting` in `/__metrics` shows whether a device can vote.
- **Storage erased during first start** can leave formation waiting indefinitely if no device finished founding. In that case a coordinated reset of storage on all devices starts a fresh cluster. Storage created by the earlier `ISERE_NODES_NEW` prototype has no founding record and requires a fresh cluster.
- **Tested on Linux and in mixed clusters** of two Linux processes with an FRDM-K64F, and with a Raspberry Pi Pico 2. The board led, ran a cron, and regained its vote after its flash storage was erased.

## What exists in JS

isère's prelude provides a Cloudflare Workers-like subset. Only these globals exist beyond the language itself:

| Global | Notes |
|---|---|
| `Request`, `Response`, `Headers` | As above. Header names are lower-cased. |
| `fetch(url, init)` | HTTP and HTTPS, 10 s timeout, responses up to 128 KB, `Connection: close`. Rejects with `TypeError('fetch failed: ...')`. A fetch to `127.0.0.1` reaches the app's own server. HTTPS verifies certificates against the CA bundle (see [CA certificates](#ca-certificates)); a board has none unless the app embeds one, and without it **HTTPS fails on a board**. |
| `connect(address, options)`, imported from `'isere:sockets'` | Outbound TCP, shaped like Workers' `connect()` from `'cloudflare:sockets'` (which isère doesn't provide under that name): `address` is `"host:port"` or `{ hostname, port }`; `options.secureTransport` `"off"` (default), `"on"` (TLS from the start, verified like HTTPS `fetch`) or `"starttls"` (plain until `socket.startTls()`). The socket has `opened`, `closed`, `close()`, `readable.getReader()` (`read()`, `cancel()`, `releaseLock()`) and `writable.getWriter()` (`write()` of bytes or a string, `close()`, `releaseLock()`); reads and writes may start before `opened` resolves. Only while handling a request; closed when that request has responded. A peer's close ends reading and closes the socket (no half-open sockets), and `writer.close()` closes the whole socket. At most 8 at once (2 on the FRDM-K64F); reads hand over up to 4 KB (1 KB). `socket.startTls({ expectedServerHostname })` (only with `"starttls"`, on an open socket with no read or write in progress) returns a new socket doing TLS over the same connection, its `opened` resolving once the server's certificate is verified for that name (default: the hostname connected to; `checkHostname: false` verifies only that the CA bundle signed it); the old socket and its reader and writer can no longer be used. `park(socket, key, { idleMs })` and `unpark(key)`, from the same module, keep an idle open socket for a later request (a connection pool): parked, it belongs to no request and is closed if the peer sends anything or closes, after `idleMs` (default 5 minutes), or when another is parked under the same key; `unpark(key)` returns it as a socket of the running request, or `null`. Parked sockets count against the limit. |
| `URL`, `URLSearchParams` | A small implementation: `protocol host hostname port pathname search hash origin href searchParams`. `URL.canParse`. No user:password, no IPv6 literals. |
| `crypto.subtle.importKey` (JWK: RSASSA-PKCS1-v1_5, ECDSA P-256; raw: HMAC, PBKDF2), `sign` and `verify` (HMAC), `verify` (RSA, ECDSA), `digest`, `deriveBits` (PBKDF2), all with SHA-256/384/512; `crypto.getRandomValues` | Signing only with HMAC; no encryption, key generation, `exportKey` or `deriveKey`. PBKDF2 runs in C, where the handler deadline can't interrupt it, so it is capped at 10,000 iterations. |
| `TextEncoder`, `TextDecoder` | UTF-8 only. |
| `atob`, `btoa` | |
| `Uint8Array.fromBase64`, `Uint8Array.fromHex`, and `toBase64()`, `toHex()` on a `Uint8Array` | As in ES2026, with `alphabet` (`base64`, `base64url`), `lastChunkHandling` and `omitPadding`; not `setFromBase64`/`setFromHex`. |
| `WebSocketPair`, `WebSocket`, `MessageEvent`, `CloseEvent` | Server-side sockets the Workers way: `const [client, server] = Object.values(new WebSocketPair())`, `server.accept()`, `server.addEventListener('message', ...)`, then `return new Response(null, { status: 101, webSocket: client })`. A non-upgrade request answered this way gets 426. `send()` takes strings and bytes; binary messages arrive as `ArrayBuffer`. Messages up to 16 KB (`ISERE_WS_MAX_MESSAGE`), 64 KB queued per socket before it is closed with 1008, a ping every 30 s. Each event gets the handler deadline: a runaway listener closes its socket with 1011, a throwing one is logged. One connection is always kept for plain HTTP, so a board with 4 connections holds 3 sockets. No outgoing sockets (`new WebSocket(url)` throws), no subprotocol negotiation or compression. |
| `setTimeout`, `setInterval`, `clearTimeout`, `clearInterval`, `queueMicrotask`, `performance.now()` | Timers belong to the request that set them and are cancelled when it responds. |
| `console.log/info/warn/error` | Output goes to the process streams on Linux and to UART on the FRDM-K64F. On the Pico 2, build with `-DDEBUG=ON` to emit JSON Lines over UART. |
| `isere.asset(name)` | A file of the app by its path (`"table.bin"`), read from flash in slices; see below. |
| `isere.spin(ms)`, `isere.alloc(bytes)` | Calibration helpers; not for apps. |

Not available: Node.js or browser APIs (`require`, `process`, `Buffer`, `fs`, `net`, `window`, `document`, `localStorage`), outgoing WebSockets, `ReadableStream` bodies, `FormData`, `Blob`, `caches`, KV or any storage. Data an app needs must be in its source, config or assets, or be fetched.

## Types in the editor

`@jeeyo/isere/types`, in the package, declares everything above, `isere:sockets` and `isere:postgres`, so VS Code (or any editor with TypeScript) completes and checks the app's JavaScript, and flags what isère or JerryScript doesn't have. An app needs a `jsconfig.json` next to its `CMakeLists.txt` (not in `app/`, where every file is served):

```json
{
  "extends": "@jeeyo/isere/types/jsconfig.app.json",
  "include": ["app/*.js"]
}
```

- Give the handler its types, `env`'s from `isere.json`:

  ```js
  /** @type {ExportedHandler<typeof import('../isere.json').env>} */
  export default {
    async fetch(request, env, ctx) { ... },
  }
  ```
- Code without annotations passes. For stricter checks add `"compilerOptions": { "strictNullChecks": true }`, which makes you handle `null` (from `headers.get()`, `isere.asset()`, `unpark()`), or `"strict": true`.
- On the command line: `npx -p typescript tsc -p jsconfig.json` (5.7 or later).
- It is for the editor only: apps are JavaScript, the build doesn't read types, and syntax JerryScript can't parse (`?.`, `??`) isn't flagged.

## Postgres

isère has a Postgres client with the API of [postgres.js](https://github.com/porsager/postgres) (the npm package `postgres`, v3). Importing it is all it takes: the build embeds `lib/postgres.js` in apps that do ([`examples/postgres`](examples/postgres)).

```js
import postgres from 'isere:postgres'

const sql = postgres(env.DATABASE_URL)                     // postgres://user:password@host:port/db
const rows = await sql`select id, name from users where id = ${id}`
await sql`insert into users ${sql(user, 'name', 'age')}`
await sql.begin(async (sql) => { await sql`update ...`; await sql`insert ...` })
await sql.end()
```

**Make `sql` in the handler, and `await sql.end()` before responding** (in a `finally`). Its connection belongs to the request; `sql.end()` parks an idle one for the next request's `sql` with the same settings, which then needs no TLS handshake or login. Without it, every request logs in anew.

What there is of postgres.js:

- **Queries:** `` sql`...` `` is lazy: it runs when awaited (or by `.execute()`), and inside another one it is a fragment. Values always travel as parameters. `sql.unsafe(text, values, { simple })` runs a string; without values, it may hold several statements. `.values()` gives rows as arrays, `.simple()` uses the simple protocol.
- **Helpers:** `sql('name')` and `sql(['a', 'b'])` (identifiers), `sql(object or objects, ...columns)` after `insert into t`, `update t set` and `select`, `` in ${sql(list)} ``, `sql.json(value)`, `sql.array(list, oid)`, `sql.typed(value, oid)`.
- **Transactions:** `sql.begin([options], fn)` and, on its `sql`, `savepoint([name], fn)`. `fn` may return an array of queries. Inside, use only the `sql` that `fn` gets: the outer one waits for the transaction to end. A failed statement undoes the transaction, even when `fn` catches it (outside a savepoint).
- **Results:** an array of rows with `.count`, `.command` and `.columns` (`{ name, type }`). `date`, `timestamp` and `timestamptz` are `Date`s, `json/jsonb` parsed, `bytea` a `Uint8Array`, arrays of the common types arrays; `int8` and `numeric` are strings (`{ types: { bigint: postgres.BigInt } }` for a `BigInt`).
- **Errors:** `postgres.PostgresError` with `code` (SQLSTATE), `detail`, `hint`, `constraint_name`...; the client's own have codes such as `CONNECTION_CLOSED` and `UNDEFINED_VALUE` (an `undefined` parameter; `{ transform: { undefined: null } }` allows it). The connection stays usable after a failed statement.
- **Options:** `host`, `port`, `database`, `username`, `password`, `ssl`, `connection`, `types`, `idle_timeout` (seconds parked, default 300, 0 for no limit), `transform.undefined`. Others, such as `max` and `prepare`, are ignored.

What differs:

- **TLS is on by default**, except for `localhost` and `127.0.0.1`, and always verified: `ssl` (or `sslmode` in the URL) `true`, `require` and `verify-full` check the certificate and its name, `verify-ca` only who signed it (a server reached by an address its certificate doesn't name), `false` or `disable` stay plain. On a board, embed the CA that signs the server's certificate (see [CA certificates](#ca-certificates)).
- **One connection per `sql`**, so queries run one at a time.
- **Results are limited**, to fit a board: over `max_rows` (default 1000) or `max_result_bytes` (default 16 KB of row data) a query rejects with `RESULT_TOO_LARGE`. Raise them where memory allows, or select less.
- `park: false` closes the connection at `sql.end()` instead of parking it. A parked connection the server dropped is replaced, and the first statement sent again once if the server had not answered it.
- A plain array parameter is a Postgres array; for one in a `json` column use `sql.json()`. A `timestamp` without a time zone is read as UTC.
- Not there: cursors, `forEach`, `describe`, `raw`, `cancel`, COPY, `listen`/`notify` helpers, `subscribe`, `file`, `reserve`, and the `camel`/`pascal`/`kebab` transforms. MD5 logins aren't supported, and cleartext ones only over TLS.

## JavaScript: write for both engines

An app runs on QuickJS (quickjs-ng, near ES2023) or JerryScript (ES2020-ish), chosen at build time with `-DISERE_JS_ENGINE=` (default: QuickJS on Linux, JerryScript on the FRDM-K64F and Pico 2). The FRDM-K64F board only fits **JerryScript**, so write for it:

- **No optional chaining (`?.`) or nullish coalescing (`??`)**: they are syntax errors in JerryScript. Use `x && x.y` and `x !== undefined && x !== null ? x : d`.
- Available in both: `let`/`const`, classes, arrow functions, `async`/`await`, Promises, template literals, destructuring, spread, ES modules, `Map`/`Set`, typed arrays, **`BigInt`**, `Array.prototype.at`, `flatMap`, `padStart`, `Object.fromEntries`, `encodeURI`/`decodeURI`.
- Check a construct on JerryScript before relying on it: build and run the app with `-DISERE_JS_ENGINE=jerryscript` on Linux (below).

## Memory: the constraint that matters on a board

On the FRDM-K64F (Cortex-M4F at 120 MHz, 256 KB of SRAM):

| Resource | Limit |
|---|---|
| JerryScript heap (everything JS: compiled code, strings, objects) | **96 KB**, of which isère's prelude uses about 20 KB |
| C heap left for connections, `fetch`, TLS | about 85 KB |
| Request head / body | 8 KB / 16 KB (431 / 413 beyond) |
| Concurrent connections | 4 (more are queued or answered 503) |
| Flash for code + embedded app | 1 MB, about 600 KB used by isère with JerryScript |

- **Source text is cheap, objects are not.** The app's source sits in flash, but compiling it puts bytecode and every string literal into the JS heap, and every object, array element and property costs heap. Large tables written as object or array literals are the usual way to run out: a 3,600-entry dictionary of short strings took about 600 KB. Keep big data out of JS objects: put it in an asset and read only the slice a request needs, compute it, or fetch it.
- `index.js` and everything it imports is loaded once, at boot, and stays resident.
- When JerryScript runs out of heap, the request gets a 500 and isère replaces the engine instance (module state is lost). Out-of-C-memory answers 503.
- **A watchdog resets a board that can't serve any more**: one that hangs or crashes, or has no room left to start a JS engine for 15 seconds. Module state is lost and the board boots as usual. `device.watchdog_reset` in `/__metrics` is `true` after such a reset. Slow JavaScript doesn't trigger it, since handlers and crons have their own deadlines. `-DISERE_WATCHDOG_MS=<ms>` builds with another time, and 0 turns it off.

## Data in flash (assets)

Large read-only data (dictionaries, lookup tables, fonts) belongs in an asset, not in JS. Put the file in the app directory. It is embedded in flash as it is and costs no JS heap until read:

```js
const t = isere.asset('table.bin')   // by its path in the app directory; null if there is none
t.byteLength                         // size in bytes
t.read(offset, length)               // a new Uint8Array copy of that slice; read() copies it all
t.text(offset, length)               // the slice decoded as UTF-8
```

- Only the slice you read lands in the JS heap, so design the file for small reads: fixed-size records, an index at the start, sorted keys for binary search.
- Out-of-range reads throw a `RangeError`. Every such file is also served over HTTP at its path; there is no way to embed one without serving it.
- Generate binary assets with a script in the app repository and commit the output, or generate them in `CMakeLists.txt` before `isere_add_app` runs.

## CA certificates

HTTPS `fetch`, `connect()` with TLS and `isere:postgres` verify the server's certificate against a CA bundle. A board has no file system, so the app embeds the bundle in flash:

```cmake
isere_add_app(my_app APP_DIRS app CA_FILE roots.pem)
```

- `roots.pem` holds PEM certificates (`-----BEGIN CERTIFICATE-----`), committed to the app repository. It is not served and JS can't read it.
- Embed only the roots the app's hosts chain to: each is parsed into C heap the first time TLS is used and stays there. `openssl s_client -connect host:443 -showcerts` shows a host's chain; the last certificate's issuer is the root to embed. A self-hosted server's own CA works the same way.
- On Linux, `ISERE_CA_FILE` (a file) wins over the embedded bundle, and without either the system's bundle (`/etc/ssl/certs/ca-certificates.crt`) is used.
- A board doesn't check certificate dates, so an expired certificate is accepted there. A CA that is rotated (a self-hosted one, say) has to be embedded again.

## Building and running

```sh
npm install                                # isère, with the libraries it builds (Node 22 or later)

# Linux, for development (the default board)
cmake -B build -DISERE_JS_ENGINE=jerryscript && cmake --build build -j
./build/<target> &                         # listens on :8080
curl -i http://127.0.0.1:8080/

# FRDM-K64F firmware (needs arm-none-eabi-gcc on PATH, in ARM_TOOLCHAIN_PATH, or in .toolchain/)
cmake -B build-k64f -DISERE_BOARD=frdm-k64f && cmake --build build-k64f -j
openocd -f interface/cmsis-dap.cfg -c "transport select swd" -f target/kx.cfg \
  -c init -c "kinetis mdm halt" -c "program build-k64f/<target>.elf verify" -c "reset run" -c shutdown
```

- You choose the board (`ISERE_BOARD`), the engine (`ISERE_JS_ENGINE`, if the board runs both) and `CMAKE_BUILD_TYPE` (`Debug` for debugging) when you build: one app is built in several ways, so they are not in `isere.json`. The board decides its memory sizes and network stack.
- Configuring ends with what the firmware will have:

  ```
  -- isère: hello-world 0.1.0 for linux
       engine      jerryscript (chosen; its default is quickjs)
       build type  RelWithDebInfo
  ```

  It also lists any optional features, why each is there, and the licence notices they add. A feature the board can't have stops the build.
- The Linux build runs on Linux only (in Docker on a Mac); the board build works on macOS and Linux.
- To build against a checkout of isère instead, for a change not released yet: `-DISERE_PATH=<checkout>`. `ISERE_WITH_OTEL` needs one: the package leaves out what only it uses.
- The board is chosen per build directory and can't change in one. The `<target>` name is the first argument of `isere_add_app` in `CMakeLists.txt`.

### Boards

Each board has its own guide, next to its port: what it needs, how to build, flash and run it, how to read its log, how to debug it (faults, resets, GDB), how to test on it, and its quirks. **Read the board's guide before building for, flashing or debugging a board.** In an app repository they are under `node_modules/@jeeyo/isere/portable/`.

| Board | `-DISERE_BOARD=` | Engine | Status | Guide |
|---|---|---|---|---|
| Linux (development, tests, CI) | `linux` (default) | QuickJS or JerryScript | validated in CI | [`portable/linux/AGENTS.md`](portable/linux/AGENTS.md) |
| NXP FRDM-K64F | `frdm-k64f` | JerryScript only | validated on hardware | [`portable/frdm-k64f/AGENTS.md`](portable/frdm-k64f/AGENTS.md) |
| Raspberry Pi Pico 2 | `pico2` | JerryScript (default) or QuickJS | validated on hardware with macOS, both engines and shared crons included | [`portable/pico2/AGENTS.md`](portable/pico2/AGENTS.md) |

A new port adds its `AGENTS.md` and a row here ([`PORTING.md`](PORTING.md) is how to write the port itself).

## Testing

- Test against a running server with plain HTTP: Node's built-in `node:test` and `fetch` need no dependencies. Start the Linux build, run the tests with the server's URL, stop it.
- Test on both engines on Linux, then on the board: a test suite that takes the base URL from an environment variable runs unchanged against `http://<board ip>:8080`.
- CI (`.github/workflows/build.yml`) builds and runs the app on Linux with both engines and builds the FRDM-K64F firmware. Building is isère's `node_modules/@jeeyo/isere/.github/actions/build-app` (toolchain, build, the firmware as an artifact; its inputs are in its `action.yml`), after `npm ci`. Add your tests after it.

## Updating isère

Dependabot opens a pull request when isère has a new version (`.github/dependabot.yml`), and the app's CI checks it. By hand: `npm install @jeeyo/isere@latest`. While isère is at 0.x, a new minor version (0.1 to 0.2) may be breaking, and `^0.1.0` doesn't take it by itself.

isère's `README.md` and `PORTING.md` (next to this file) have the details behind it. When isère changes what apps see (an API, a limit, a build step), this file changes with it, and so does the template, [`jeeyo/isere-hello-world`](https://github.com/jeeyo/isere-hello-world).

### Licences, when upgrading a dependency

isère and its apps must not have to become LGPL or GPL. **Before moving a submodule in `3rdparty/` to another commit, or adding one, compare its licence file at the old and new commits** (`git -C 3rdparty/<name> diff <old> <new> -- 'LICENSE*' 'COPYING*'`), and look for files with a licence of their own among the sources isère compiles. If the terms got stricter, stop and ask the maintainer.

- **dqlite** (`ISERE_WITH_RAFT`, which `nodes` in `isere.json` turns on) is LGPL-3.0 **with an exception for static linking**. Firmware links it statically, and without the exception whoever distributes it would have to give users the app's object code or source for relinking, so an upgrade that drops or narrows the exception is not acceptable. Compile its files unmodified and keep isère's adaptations in `src/raft/compat`: changes to dqlite's own files must be published under the LGPL.
- **Mbed TLS** is Apache-2.0 *or* GPL-2.0-or-later, and isère uses it under Apache-2.0: an upgrade must keep that choice.
- **NXP's SDK** repository is under NXP's own agreement: only take files marked BSD-3-Clause into `portable/frdm-k64f/sdk/`.
- The rest are permissive (MIT, BSD, Apache-2.0, ISC, Zlib, Unicode) and ask for their notices to go with the firmware. That includes newlib, which the board toolchain links in: check it when changing the toolchain.
- After an upgrade, or when adding a dependency or copying in someone's code, update `THIRD_PARTY_NOTICES.md` and the copies in `licenses/`.
- **An app that distributes its firmware or binary includes `THIRD_PARTY_NOTICES.md` and `licenses/` from `node_modules/@jeeyo/isere/` with it**, whatever its build options.

## isère's version numbers

This is about isère itself (`package.json`), not apps: an app may set a `version` in `isere.json` and number it as it likes, or leave it out. isère uses [semantic versioning](https://semver.org). **With every change to isère, tell the user whether it is a patch, a feature or a breaking change, and why, and suggest the next version number.** The user decides; don't change the version, tag or publish without their answer.

| Change | Version | At 0.x |
|---|---|---|
| **Patch**: a fix or an internal change; apps change nothing | 1.2.3 → 1.2.4 | 0.1.2 → 0.1.3 |
| **Feature**: something new, and all that worked still does | 1.2.3 → 1.3.0 | 0.1.2 → 0.1.3 |
| **Breaking**: something that worked has to be changed | 1.2.3 → 2.0.0 | 0.1.2 → 0.2.0 |

- At 0.x, npm's `^` takes the last number by itself but not the middle one, so only a breaking change moves the middle one.
- A release takes the highest kind among its changes since the last one.
- What counts is what an app sees: the JS API and its types, module names, `isere.json`, the CMake functions and options, `build-app`'s inputs, limits, supported boards.
- Changes to documentation, tests or CI alone need no release.
