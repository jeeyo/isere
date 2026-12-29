# Developing an isère app

How every [isère](https://github.com/jeeyo/isere) app works: HTTP endpoints written in JavaScript, embedded into firmware for a microcontroller board or into a Linux binary. isère is the runtime (FreeRTOS, a JS engine, an HTTP server). An app repository (start from [`jeeyo/isere-hello-world`](https://github.com/jeeyo/isere-hello-world)) has isère in `isere/` as a git submodule, and this file at `isere/AGENTS.md`; the app's own `AGENTS.md` says what that app is and does, and leaves the rest to this file.

Change the app, not isère: an isère change belongs in isère's own repository, after which the app updates its submodule. An app keeps nothing of isère's outside `isere/`: no copies of its build files, toolchain setup or guides, only links to them. (Working on isère itself? `README.md`, `tools/README.md` and `PORTING.md` here are for that; this file is about apps.)

## Layout

```
CMakeLists.txt        include(isere/cmake/isere_import.cmake) → project() → isere_init() → isere_add_app(<target> APP_DIRS app)
isere.json            the app's name, description, version and env
app/index.js          the handler: every request that isn't a file in app/
app/*.js              other modules index.js imports, by file name
app/<anything else>   served as it is at its path (an index.html at its directory too), and readable with isere.asset()
AGENTS.md             what this app is: its endpoints, files, config and tests; points here for the rest
CLAUDE.md             @AGENTS.md and @isere/AGENTS.md, so Claude reads both
.github/              CI, which builds with isère's build-app action, and Dependabot, which proposes isère updates
isere/                isère (submodule); its examples/jwks is a larger example (JWT verification)
```

`isere_add_app(<target> APP_DIRS dir1 dir2 ...)` embeds every file of each directory into the firmware at build time, as C arrays in flash. Nothing is read from a file system at run time. With several directories, later ones are laid over earlier ones: a file of the same name replaces the earlier one.

## isere.json

At the repository root, next to `CMakeLists.txt` (not in `app/`, where every file is served). `isere_add_app` reads it from the directory of the `CMakeLists.txt` that calls it, or from `MANIFEST <file>`. It is optional, and so is every key:

```json
{
  "name": "hello-world",
  "description": "A starting point for an isère app",
  "version": "0.1.0",
  "env": { "greeting": "hello" }
}
```

- **`env`** reaches the handler as its `env` argument. On the Linux build, the `ISERE_CONFIG` environment variable (JSON) is merged over it.
- **`name`** (default: the CMake target) and **`version`** are reported at `GET /__version` and in the boot log. They may only use letters, digits and `. _ - @ /` (name) or `. + _ -` (version).
- **`description`** is embedded, for whoever reads the firmware.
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
- isère's own endpoints are always there: `GET /__version` (name and version from `isere.json`, build ID and engine) and `GET /__metrics` (see [Measuring](#measuring)). Don't use these paths.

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
- A thrown error or a rejected promise answers **500**; a handler that hasn't answered after **5 s** gets **504**, and a busy loop is interrupted at that deadline.
- Modules import each other with relative names: `import { verify } from './jwt.js'`. Module-level state (caches, counters) persists across requests; it is lost if the engine instance is replaced after an out-of-memory error.
- **Work ends with the response.** When a handler responds, isère cancels that request's pending timers and `fetch`es. `ctx.waitUntil(promise)` exists for compatibility but does not extend the request, so finish everything before responding.

## What exists in JS

isère's prelude provides a Cloudflare Workers-like subset. Only these globals exist beyond the language itself:

| Global | Notes |
|---|---|
| `Request`, `Response`, `Headers` | As above. Header names are lower-cased. |
| `fetch(url, init)` | HTTP and HTTPS, 10 s timeout, responses up to 128 KB, `Connection: close`. Rejects with `TypeError('fetch failed: ...')`. A fetch to `127.0.0.1` reaches the app's own server. HTTPS verifies certificates against a CA bundle read from a file (`ISERE_CA_FILE` on Linux); boards have no CA bundle yet, so **HTTPS fetches fail on a board** and only plain HTTP works there. |
| `URL`, `URLSearchParams` | A small implementation: `protocol host hostname port pathname search hash origin href searchParams`. `URL.canParse`. No user:password, no IPv6 literals. |
| `crypto.subtle.importKey` (JWK: RSASSA-PKCS1-v1_5, ECDSA P-256), `verify`, `digest` (SHA-256/384/512); `crypto.getRandomValues` | No signing, encryption or key generation. |
| `TextEncoder`, `TextDecoder` | UTF-8 only. |
| `atob`, `btoa` | |
| `WebSocketPair`, `WebSocket`, `MessageEvent`, `CloseEvent` | Server-side sockets the Workers way: `const [client, server] = Object.values(new WebSocketPair())`, `server.accept()`, `server.addEventListener('message', ...)`, then `return new Response(null, { status: 101, webSocket: client })`. A non-upgrade request answered this way gets 426. `send()` takes strings and bytes; binary messages arrive as `ArrayBuffer`. Messages up to 16 KB (`ISERE_WS_MAX_MESSAGE`), 64 KB queued per socket before it is closed with 1008, a ping every 30 s. Each event gets the handler deadline: a runaway listener closes its socket with 1011, a throwing one is logged. One connection is always kept for plain HTTP, so a board with 4 connections holds 3 sockets. No outgoing sockets (`new WebSocket(url)` throws), no subprotocol negotiation or compression. |
| `setTimeout`, `setInterval`, `clearTimeout`, `clearInterval`, `queueMicrotask`, `performance.now()` | Timers belong to the request that set them and are cancelled when it responds. |
| `console.log/info/warn/error` | Lines go to stderr on Linux and to the UART on a board. |
| `isere.asset(name)` | A file of the app by its path (`"table.bin"`), read from flash in slices; see below. |
| `isere.spin(ms)`, `isere.alloc(bytes)` | Calibration helpers; not for apps. |

Not available: Node.js or browser APIs (`require`, `process`, `Buffer`, `fs`, `window`, `document`, `localStorage`), outgoing WebSockets, `ReadableStream` bodies, `FormData`, `Blob`, `caches`, KV or any storage. Data an app needs must be in its source, config or assets, or be fetched.

## JavaScript: write for both engines

An app runs on QuickJS (quickjs-ng, near ES2023) or JerryScript (ES2020-ish), chosen at build time with `-DJS_RUNTIME=`. The FRDM-K64F board only fits **JerryScript**, so write for it:

- **No optional chaining (`?.`) or nullish coalescing (`??`)**: they are syntax errors in JerryScript. Use `x && x.y` and `x !== undefined && x !== null ? x : d`.
- Available in both: `let`/`const`, classes, arrow functions, `async`/`await`, Promises, template literals, destructuring, spread, ES modules, `Map`/`Set`, typed arrays, **`BigInt`**, `Array.prototype.at`, `flatMap`, `padStart`, `Object.fromEntries`, `encodeURI`/`decodeURI`.
- Check a construct on JerryScript before relying on it: build and run the app with `-DJS_RUNTIME=jerryscript` on Linux (below).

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
- `index.js` and everything it imports is loaded once, at boot, and stays resident. `/__metrics` reports its resident size (the route with path `*`).
- Garbage collection runs whenever the JS heap grows by 1/32 of its size (3 KB on the board), so its cost spreads evenly over requests rather than pausing occasionally.
- When JerryScript runs out of heap, the request gets a 500 and isère replaces the engine instance (module state is lost). Out-of-C-memory answers 503.
- CPU: a minimal JS handler costs about 3 ms per request on the board; an RS256 signature verification about 90 ms.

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

## Building and running

```sh
# once: isère and only the submodules it needs (not --recursive: that pulls SDKs no board here needs)
git submodule update --init isere
git -C isere submodule update --init 3rdparty/FreeRTOS 3rdparty/quickjs 3rdparty/jerryscript 3rdparty/mbedtls 3rdparty/lwip

# Linux, for development (the default board)
cmake -B build -DJS_RUNTIME=jerryscript && cmake --build build -j
./build/<target> &                         # listens on :8080
curl -i http://127.0.0.1:8080/

# FRDM-K64F firmware (needs arm-none-eabi-gcc on PATH, in ARM_TOOLCHAIN_PATH, or in .toolchain/)
cmake -B build-k64f -DISERE_BOARD=frdm-k64f -DJS_RUNTIME=jerryscript && cmake --build build-k64f -j
openocd -f interface/cmsis-dap.cfg -c "transport select swd" -f target/kx.cfg \
  -c init -c "kinetis mdm halt" -c "program build-k64f/<target>.elf verify" -c "reset run" -c shutdown
```

- The Linux build runs on Linux only (in Docker on a Mac); the board build works on macOS and Linux.
- The board is chosen per build directory and can't change in one. The `<target>` name is the first argument of `isere_add_app` in `CMakeLists.txt`.

### Boards

Each board has its own guide, next to its port: what it needs, how to build, flash and run it, how to read its log, how to debug it (faults, resets, GDB), how to test on it, and its quirks. **Read the board's guide before building for, flashing or debugging a board.** In an app repository they are under `isere/portable/`.

| Board | `-DISERE_BOARD=` | Engine | Status | Guide |
|---|---|---|---|---|
| Linux (development, tests, CI) | `linux` (default) | QuickJS or JerryScript | validated in CI | [`portable/linux/AGENTS.md`](portable/linux/AGENTS.md) |
| NXP FRDM-K64F | `frdm-k64f` | JerryScript only | validated on hardware | [`portable/frdm-k64f/AGENTS.md`](portable/frdm-k64f/AGENTS.md) |
| Raspberry Pi Pico 2 | `pico2` | QuickJS or JerryScript | builds; not yet run on hardware | [`portable/pico2/AGENTS.md`](portable/pico2/AGENTS.md) |

A new port adds its `AGENTS.md` and a row here ([`PORTING.md`](PORTING.md) is how to write the port itself).

## Testing

- Test against a running server with plain HTTP: Node's built-in `node:test` and `fetch` need no dependencies. Start the Linux build, run the tests with the server's URL, stop it.
- Test on both engines on Linux, then on the board: a test suite that takes the base URL from an environment variable runs unchanged against `http://<board ip>:8080`.
- CI (`.github/workflows/build.yml`) builds and runs the app on Linux with both engines and builds the FRDM-K64F firmware. Building is isère's `isere/.github/actions/build-app` (submodules, toolchain, build, the firmware as an artifact; its inputs are in its `action.yml`), after `git submodule update --init isere`. Add your tests after it.

## Measuring

Every response has a `Server-Timing` header: `wall`, `cpu` (ms), `alloc`, `peak`, `net` (bytes) and `conn` (bytes the connection held). `GET /__metrics` (add `?gc=1` to collect garbage first) reports:

- `device`: `heap_size`, `heap_free`, `heap_min_free`, `heap_in_use`, `cpu_utilisation`, `httpd_stack_used`;
- `js`: `heap_used` (the JS heap) and `restarts` (engine instances replaced after running out of memory);
- `routes[]`: `count`, `errors`, `p50_us`, `p99_us`, `mean_cpu_us`, `mean_alloc` and `resident` (JS heap) for `index.js` (path `*`) and for each static file; 404s and 405s that never reached JS are under `(unrouted)`.

Check `js.heap_used` and `index.js`'s `resident` after exercising every path, and `heap_min_free` after a load test: on the board the JS heap must stay well under 96 KB.

## Updating isère

Dependabot opens a pull request when isère's `main` moves (`.github/dependabot.yml`), and the app's CI checks it. By hand:

```sh
git -C isere fetch && git -C isere checkout <commit-or-tag>
git -C isere submodule update --init 3rdparty/FreeRTOS 3rdparty/quickjs 3rdparty/jerryscript 3rdparty/mbedtls 3rdparty/lwip
```

isère's `README.md`, `PORTING.md` and `BENCHMARK.md` (next to this file) have the details behind it. When isère changes what apps see (an API, a limit, a build step), this file changes with it, and so does the template, [`jeeyo/isere-hello-world`](https://github.com/jeeyo/isere-hello-world).
