// The globals isère adds to the language (src/prelude.js, src/prelude/*.js).

// ------------------------------------------------------------------ the handler

type MaybePromise<T> = T | Promise<T>

/**
 * What `index.js` exports by default. `Env` is the shape of `env`, which can be taken from
 * isere.json: `ExportedHandler<typeof import('../isere.json').env>` in a `@type` comment
 * above `export default`.
 */
interface ExportedHandler<Env = any> {
  /**
   * Answers a request. A string is a 200 of `text/plain`; a thrown error or a rejection
   * answers 500, and no answer within 5 seconds 504.
   */
  fetch?(request: Request, env: Env, ctx: ExecutionContext): MaybePromise<Response | string>
  /**
   * Runs at the times of `triggers.crons` in isere.json. The run is over when what it returns
   * and everything given to `ctx.waitUntil()` has settled, or after 60 seconds.
   */
  scheduled?(controller: ScheduledController, env: Env, ctx: ExecutionContext): MaybePromise<void>
}

interface ScheduledController {
  /** The expression that is due, as written in isere.json. */
  readonly cron: string
  /** When it was due, in milliseconds since 1970: the start of a minute. */
  readonly scheduledTime: number
  readonly type: 'scheduled'
  /** Does nothing, as isère repeats no run; there for compatibility. */
  noRetry(): void
}

interface ExecutionContext {
  /**
   * In `scheduled()`, the run waits for the promise. In `fetch()` it only logs a rejection and
   * does **not** keep the request alive: work ends with the response.
   */
  waitUntil(promise: unknown): void
  /** Does nothing; there for compatibility. */
  passThroughOnException(): void
}

// ------------------------------------------------------------------ console, timers

interface Console {
  log(...data: unknown[]): void
  info(...data: unknown[]): void
  debug(...data: unknown[]): void
  trace(...data: unknown[]): void
  warn(...data: unknown[]): void
  error(...data: unknown[]): void
}
/** Writes lines to stderr on Linux and to the UART on a board. */
declare const console: Console

/** Cancelled when the request that set it has responded. */
declare function setTimeout<Args extends unknown[]>(callback: (...args: Args) => void, ms?: number, ...args: Args): number
/** Cancelled when the request that set it has responded. */
declare function setInterval<Args extends unknown[]>(callback: (...args: Args) => void, ms?: number, ...args: Args): number
declare function clearTimeout(id?: number | null): void
declare function clearInterval(id?: number | null): void
declare function queueMicrotask(callback: () => void): void

declare const performance: {
  /** Milliseconds, for measuring durations. */
  now(): number
}

// ------------------------------------------------------------------ bytes

type BufferSource = ArrayBuffer | ArrayBufferView

/** UTF-8 only. */
interface TextEncoder {
  readonly encoding: 'utf-8'
  encode(text?: string): Uint8Array<ArrayBuffer>
}
declare const TextEncoder: { prototype: TextEncoder; new (): TextEncoder }

/** UTF-8 only. */
interface TextDecoder {
  readonly encoding: 'utf-8'
  decode(data?: BufferSource): string
}
declare const TextDecoder: { prototype: TextDecoder; new (label?: 'utf-8' | 'utf8'): TextDecoder }

/** Base64 to a binary string. `Uint8Array.fromBase64()` gives bytes. */
declare function atob(base64: string): string
/** A binary string (Latin-1) to base64. `toBase64()` on a `Uint8Array` takes bytes. */
declare function btoa(binary: string): string

type Base64Alphabet = 'base64' | 'base64url'

interface Uint8ArrayConstructor {
  fromBase64(base64: string, options?: {
    alphabet?: Base64Alphabet
    lastChunkHandling?: 'loose' | 'strict' | 'stop-before-partial'
  }): Uint8Array<ArrayBuffer>
  fromHex(hex: string): Uint8Array<ArrayBuffer>
}
interface Uint8Array<TArrayBuffer extends ArrayBufferLike> {
  toBase64(options?: { alphabet?: Base64Alphabet; omitPadding?: boolean }): string
  toHex(): string
}

// ------------------------------------------------------------------ HTTP

/** Entries that are `undefined` or `null` are left out. */
type HeadersInit = Headers | [name: string, value: string][] | Record<string, string | null | undefined>

/** Names are lower-cased. */
interface Headers {
  /** Adds to a header already there, after a comma. */
  append(name: string, value: string): void
  set(name: string, value: string): void
  get(name: string): string | null
  has(name: string): boolean
  delete(name: string): void
  forEach(callback: (value: string, name: string, headers: Headers) => void, thisArg?: unknown): void
  entries(): IterableIterator<[name: string, value: string]>
  keys(): IterableIterator<string>
  values(): IterableIterator<string>
  [Symbol.iterator](): IterableIterator<[name: string, value: string]>
}
declare const Headers: { prototype: Headers; new (init?: HeadersInit | null): Headers }

/** isère has no streams, `FormData` or `Blob`. */
type BodyInit = string | BufferSource

interface Body {
  readonly bodyUsed: boolean
  text(): Promise<string>
  json<T = any>(): Promise<T>
  arrayBuffer(): Promise<ArrayBuffer>
}

interface RequestInit {
  method?: string
  headers?: HeadersInit
  body?: BodyInit | null
}
interface Request extends Body {
  /** In a handler, `http://<Host header><path>?<query>`. */
  readonly url: string
  /** In upper case. */
  readonly method: string
  readonly headers: Headers
}
declare const Request: { prototype: Request; new (input: Request | URL | string, init?: RequestInit): Request }

interface ResponseInit {
  /** 100 to 599; 200 unless given. */
  status?: number
  statusText?: string
  headers?: HeadersInit
  /** The client end of a `WebSocketPair`, with status 101. */
  webSocket?: WebSocket | null
}
interface Response extends Body {
  readonly status: number
  readonly statusText: string
  readonly headers: Headers
  /** Whether the status is 200 to 299. */
  readonly ok: boolean
  readonly webSocket: WebSocket | null
}
declare const Response: {
  prototype: Response
  new (body?: BodyInit | null, init?: ResponseInit): Response
  /** A response of `application/json`. */
  json(data: unknown, init?: ResponseInit): Response
}

/**
 * HTTP and HTTPS, with a 10 second timeout and responses up to 128 KB. Rejects with a
 * `TypeError`. On a board, HTTPS needs a CA bundle embedded in the app (`CA_FILE`).
 */
declare function fetch(input: Request | URL | string, init?: RequestInit): Promise<Response>

// ------------------------------------------------------------------ URL

/** No user:password and no IPv6 literals. */
interface URL {
  protocol: string
  host: string
  pathname: string
  search: string
  hash: string
  readonly hostname: string
  readonly port: string
  readonly origin: string
  readonly href: string
  readonly searchParams: URLSearchParams
  toString(): string
  toJSON(): string
}
declare const URL: {
  prototype: URL
  new (url: string | URL, base?: string | URL): URL
  canParse(url: string | URL, base?: string | URL): boolean
}

/** Read-only: isère has no `append`, `set`, `delete` or iteration. */
interface URLSearchParams {
  get(name: string): string | null
  getAll(name: string): string[]
  has(name: string): boolean
  toString(): string
}
declare const URLSearchParams: {
  prototype: URLSearchParams
  new (init?: string | URLSearchParams | null): URLSearchParams
}

// ------------------------------------------------------------------ crypto

// (string & {}) keeps the names as suggestions while plain strings, as objects in
// JavaScript have, are accepted
/** SHA-1 is not supported. */
type HashName = 'SHA-256' | 'SHA-384' | 'SHA-512' | (string & {})
type HashAlgorithm = HashName | { name: HashName }
type KeyUsage = 'sign' | 'verify' | 'deriveBits'

/** A public RSA or P-256 key. */
interface JsonWebKey {
  kty?: string
  alg?: string
  kid?: string
  use?: string
  key_ops?: string[]
  /** RSA */
  n?: string
  e?: string
  /** EC */
  crv?: string
  x?: string
  y?: string
}

interface CryptoKey {
  readonly type: 'public' | 'secret'
  readonly algorithm: { name: string; hash?: { name: string }; namedCurve?: string; length?: number }
  readonly extractable: boolean
  readonly usages: KeyUsage[]
}
declare const CryptoKey: { prototype: CryptoKey }

type SignatureAlgorithm = 'HMAC' | 'RSASSA-PKCS1-v1_5' | (string & {})

interface SubtleCrypto {
  /** A public key: RSASSA-PKCS1-v1_5, or ECDSA with P-256. */
  importKey(
    format: 'jwk',
    key: JsonWebKey,
    algorithm: { name: 'RSASSA-PKCS1-v1_5' | 'ECDSA' | (string & {}); hash?: HashAlgorithm; namedCurve?: 'P-256' | (string & {}) },
    extractable: boolean,
    usages: KeyUsage[],
  ): Promise<CryptoKey>
  /** A secret: HMAC, or PBKDF2 (never extractable). */
  importKey(
    format: 'raw',
    key: BufferSource,
    algorithm: 'PBKDF2' | { name: 'PBKDF2' } | { name: 'HMAC'; hash: HashAlgorithm; length?: number },
    extractable: boolean,
    usages: KeyUsage[],
  ): Promise<CryptoKey>
  /** HMAC only. */
  sign(algorithm: 'HMAC' | { name: 'HMAC' }, key: CryptoKey, data: BufferSource): Promise<ArrayBuffer>
  /** HMAC, RSASSA-PKCS1-v1_5, or ECDSA (`{ name: 'ECDSA', hash }`). */
  verify(
    algorithm: SignatureAlgorithm | { name: SignatureAlgorithm; hash?: HashAlgorithm },
    key: CryptoKey,
    signature: BufferSource,
    data: BufferSource,
  ): Promise<boolean>
  digest(algorithm: HashAlgorithm, data: BufferSource): Promise<ArrayBuffer>
  /** PBKDF2, with at most 10,000 iterations. `length` is in bits, a multiple of 8. */
  deriveBits(
    algorithm: { name: 'PBKDF2'; hash: HashAlgorithm; salt: BufferSource; iterations: number },
    key: CryptoKey,
    length: number,
  ): Promise<ArrayBuffer>
}

declare const crypto: {
  readonly subtle: SubtleCrypto
  /** Fills the array and returns it. */
  getRandomValues<T extends ArrayBufferView>(array: T): T
}

// ------------------------------------------------------------------ WebSockets

interface MessageEvent {
  readonly type: string
  /** Text as a string, binary as an `ArrayBuffer`. */
  readonly data: string | ArrayBuffer
}
declare const MessageEvent: {
  prototype: MessageEvent
  new (type: string, init?: { data?: string | ArrayBuffer }): MessageEvent
}

interface CloseEvent {
  readonly type: string
  readonly code: number
  readonly reason: string
  readonly wasClean: boolean
}
declare const CloseEvent: {
  prototype: CloseEvent
  new (type: string, init?: { code?: number; reason?: string; wasClean?: boolean }): CloseEvent
}

interface WebSocketEventMap {
  message: MessageEvent
  close: CloseEvent
}

/** One end of a `WebSocketPair`. Only the server end has working methods. */
interface WebSocket {
  /** 0 connecting, 1 open, 2 closing, 3 closed */
  readonly readyState: 0 | 1 | 2 | 3
  /** Starts events; call it before `send()`. */
  accept(): void
  /** Up to 16 KB a message. */
  send(data: string | BufferSource): void
  /** `code` is 1000 (the default) or 3000 to 4999, `reason` up to 123 bytes. */
  close(code?: number, reason?: string): void
  addEventListener<K extends keyof WebSocketEventMap>(type: K, listener: (this: WebSocket, event: WebSocketEventMap[K]) => void): void
  removeEventListener<K extends keyof WebSocketEventMap>(type: K, listener: (this: WebSocket, event: WebSocketEventMap[K]) => void): void
  onmessage: ((this: WebSocket, event: MessageEvent) => void) | null
  onclose: ((this: WebSocket, event: CloseEvent) => void) | null
}
/** isère has no outgoing WebSockets, so this can't be constructed: use `new WebSocketPair()`. */
declare const WebSocket: {
  prototype: WebSocket
  readonly CONNECTING: 0
  readonly OPEN: 1
  readonly CLOSING: 2
  readonly CLOSED: 3
}

/**
 * ```js
 * const [client, server] = Object.values(new WebSocketPair())
 * server.accept()
 * server.addEventListener('message', (event) => server.send(event.data))
 * return new Response(null, { status: 101, webSocket: client })
 * ```
 */
declare const WebSocketPair: { new (): { 0: WebSocket; 1: WebSocket } }

// ------------------------------------------------------------------ isere

/** A file of the app, in flash. Only the slices read are copied into the JS heap. */
interface IsereAsset {
  readonly name: string
  readonly byteLength: number
  /** A copy of a slice, or of everything. Throws a `RangeError` out of range. */
  read(offset?: number, length?: number): Uint8Array<ArrayBuffer>
  /** A slice decoded as UTF-8. */
  text(offset?: number, length?: number): string
}

declare const isere: {
  /** A file by its path in the app directory (`"table.bin"`), or `null`. Not the app's own modules. */
  asset(name: string): IsereAsset | null
  /** For calibration, not for apps: busy-loops. */
  spin(ms: number): void
  /** For calibration, not for apps: allocates and frees. */
  alloc(bytes: number): void
}
