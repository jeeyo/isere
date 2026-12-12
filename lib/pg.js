// A Postgres client for isère apps: the wire protocol (v3) in JS over a socket from
// connect(), with SCRAM-SHA-256 through crypto.subtle. Add it to an app with
// isere_add_app(<target> APP_DIRS <isère>/lib app) and import './pg.js'.
//
//   import { connect } from 'isere:sockets'
//   import { postgres } from './pg.js'
//
//   const sql = postgres(env.DATABASE_URL, { connect })   // ...?sslmode=require for TLS
//   const rows = await sql`select id, name from users where id = ${id}`
//   await sql.begin(async (tx) => { await tx`update ...`; await tx`insert ...` })
//   await sql.end()
//
// With park and unpark from 'isere:sockets' too ({ connect, park, unpark }), sql.end() keeps
// an idle connection for the next request instead of closing it, which saves the next
// request a TLS handshake and a SCRAM login.
//
// Values in a template always travel as parameters, never as SQL text. It takes connect
// from its caller rather than importing it, so the same file runs on Workers.
// Written for JerryScript: no optional chaining, nullish coalescing or class fields.

const PROTOCOL = 196608   // 3.0
const SSL_REQUEST = 80877103

// sslmode, as libpq spells it, but stricter: require and verify-full both verify the chain
// against the CA bundle and the host's name; verify-ca, the chain only (for a server whose
// certificate names another host, e.g. a Kubernetes Service reached by IP)
const SSLMODES = { disable: false, require: true, 'verify-ca': true, 'verify-full': true }

// type OIDs whose text form becomes something other than a string
const BOOL = 16, BYTEA = 17, INT8 = 20, INT2 = 21, INT4 = 23, OID = 26, JSON_ = 114, FLOAT4 = 700,
  FLOAT8 = 701, JSONB = 3802

const encoder = new TextEncoder()
const decoder = new TextDecoder()

export class PostgresError extends Error {
  constructor(fields) {
    super(fields.M || 'postgres error')
    this.name = 'PostgresError'
    this.severity = fields.V || fields.S
    this.code = fields.C
    this.detail = fields.D
    this.hint = fields.H
    this.position = fields.P
    this.schema = fields.s
    this.table = fields.t
    this.column = fields.c
    this.constraint = fields.n
  }
}

// ------------------------------------------------------------------ bytes

function concat(a, b) {
  if (a.length === 0) return b
  const out = new Uint8Array(a.length + b.length)
  out.set(a)
  out.set(b, a.length)
  return out
}

function toBase64(bytes) {
  if (typeof bytes.toBase64 === 'function') return bytes.toBase64()
  let s = ''
  for (let i = 0; i < bytes.length; i++) s += String.fromCharCode(bytes[i])
  return btoa(s)
}

function fromBase64(text) {
  if (typeof Uint8Array.fromBase64 === 'function') return Uint8Array.fromBase64(text)
  const s = atob(text)
  const out = new Uint8Array(s.length)
  for (let i = 0; i < s.length; i++) out[i] = s.charCodeAt(i)
  return out
}

function hexBytes(hex) {
  if (typeof Uint8Array.fromHex === 'function') return Uint8Array.fromHex(hex)
  const out = new Uint8Array(hex.length / 2)
  for (let i = 0; i < out.length; i++) out[i] = parseInt(hex.substr(i * 2, 2), 16)
  return out
}

function bytesHex(bytes) {
  if (typeof bytes.toHex === 'function') return bytes.toHex()
  let s = ''
  for (let i = 0; i < bytes.length; i++) s += (bytes[i] < 16 ? '0' : '') + bytes[i].toString(16)
  return s
}

// A message for the server: its type byte (none for the startup message), then the
// length, then the parts (strings end with a NUL; numbers are written as Int16 or Int32).
// Written into one growing buffer with plain byte arithmetic: a typed array or DataView
// per field is what costs on JerryScript. Several messages can go in one Writer:
// begin(type) ... end(), then done() for all of them.
class Writer {
  constructor() { this.b = new Uint8Array(128); this.o = 0; this.at = 0 }
  room(n) {
    if (this.o + n <= this.b.length) return
    let size = this.b.length * 2
    while (size < this.o + n) size *= 2
    const b = new Uint8Array(size)
    b.set(this.b.subarray(0, this.o))
    this.b = b
  }
  byte(n) { this.room(1); this.b[this.o++] = n; return this }
  int16(n) { this.room(2); this.b[this.o++] = (n >> 8) & 255; this.b[this.o++] = n & 255; return this }
  int32(n) {
    this.room(4)
    const b = this.b
    b[this.o] = (n >>> 24) & 255; b[this.o + 1] = (n >>> 16) & 255; b[this.o + 2] = (n >>> 8) & 255; b[this.o + 3] = n & 255
    this.o += 4
    return this
  }
  cstr(s) { if (s.length) this.bytes(encoder.encode(s)); this.room(1); this.b[this.o++] = 0; return this }
  bytes(x) { this.room(x.length); this.b.set(x, this.o); this.o += x.length; return this }
  // a message: its type byte (none for the startup message and SSLRequest), its length
  begin(type) {
    if (type) { this.room(1); this.b[this.o++] = type.charCodeAt(0) }
    this.room(4)
    this.at = this.o
    this.o += 4
    return this
  }
  end() {
    const b = this.b, at = this.at, len = this.o - at
    b[at] = (len >>> 24) & 255; b[at + 1] = (len >>> 16) & 255; b[at + 2] = (len >>> 8) & 255; b[at + 3] = len & 255
    return this
  }
  done() { return this.b.subarray(0, this.o) }
}

// a big-endian Int32 at b[o]
function int32At(b, o) { return (b[o] << 24) | (b[o + 1] << 16) | (b[o + 2] << 8) | b[o + 3] }

// reads a message's fields: Int16, Int32, NUL-terminated strings, raw bytes
class Reader {
  constructor(bytes) { this.b = bytes; this.o = 0 }
  int16() { const n = (this.b[this.o] << 8) | this.b[this.o + 1]; this.o += 2; return n & 0x8000 ? n - 0x10000 : n }
  int32() { const n = int32At(this.b, this.o); this.o += 4; return n }
  byte() { return this.b[this.o++] }
  cstr() {
    let end = this.b.indexOf(0, this.o)
    if (end < 0) end = this.b.length
    const s = end > this.o ? decoder.decode(this.b.subarray(this.o, end)) : ''
    this.o = end + 1
    return s
  }
  take(n) { const out = this.b.subarray(this.o, this.o + n); this.o += n; return out }
  rest() { return this.take(this.b.length - this.o) }
}

// ------------------------------------------------------------------ values

function encodeValue(v) {
  if (v === null || v === undefined) return null
  if (v instanceof Uint8Array) return '\\x' + bytesHex(v)
  if (v instanceof ArrayBuffer) return '\\x' + bytesHex(new Uint8Array(v))
  if (v instanceof Date) return v.toISOString()
  if (typeof v === 'boolean') return v ? 't' : 'f'
  if (typeof v === 'object') return JSON.stringify(v)
  return String(v)
}

function decodeValue(text, type, options) {
  switch (type) {
    case BOOL: return text === 't'
    case INT2: case INT4: case OID: return Number(text)
    case INT8: return options.bigint ? BigInt(text) : text
    case FLOAT4: case FLOAT8: return Number(text)   // NaN and Infinity too
    case JSON_: case JSONB: return JSON.parse(text)
    case BYTEA: return text.slice(0, 2) === '\\x' ? hexBytes(text.slice(2)) : encoder.encode(text)
    default: return text
  }
}

// postgres://user:password@host:port/database?sslmode=...
function parseUrl(url) {
  const m = /^postgres(?:ql)?:\/\/(?:([^:@/]*)(?::([^@/]*))?@)?([^:/?]+)(?::(\d+))?(?:\/([^?]*))?(?:\?(.*))?$/.exec(String(url))
  if (!m) throw new TypeError('not a postgres:// URL')
  const params = {}
  if (m[6]) {
    for (const pair of m[6].split('&')) {
      const eq = pair.indexOf('=')
      if (eq > 0) params[decodeURIComponent(pair.slice(0, eq))] = decodeURIComponent(pair.slice(eq + 1))
    }
  }
  const user = m[1] ? decodeURIComponent(m[1]) : 'postgres'
  const host = m[3]
  const local = host === 'localhost' || host === '127.0.0.1'
  const sslmode = params.sslmode || (local ? 'disable' : 'require')
  if (!(sslmode in SSLMODES)) throw new TypeError('sslmode must be disable, require, verify-ca or verify-full')
  return {
    user,
    sslmode,
    tls: SSLMODES[sslmode],
    password: m[2] !== undefined ? decodeURIComponent(m[2]) : '',
    host,
    port: m[4] ? Number(m[4]) : 5432,
    database: m[5] ? decodeURIComponent(m[5]) : user,
    params,
  }
}

// ------------------------------------------------------------------ SCRAM-SHA-256

async function hmac(key, data) {
  const k = await crypto.subtle.importKey('raw', key, { name: 'HMAC', hash: 'SHA-256' }, false, ['sign'])
  return new Uint8Array(await crypto.subtle.sign('HMAC', k, typeof data === 'string' ? encoder.encode(data) : data))
}

function xor(a, b) {
  const out = new Uint8Array(a.length)
  for (let i = 0; i < a.length; i++) out[i] = a[i] ^ b[i]
  return out
}

class Scram {
  constructor(password) {
    this.password = password
    this.nonce = toBase64(crypto.getRandomValues(new Uint8Array(18)))
    this.firstBare = 'n=,r=' + this.nonce
  }

  first() { return 'n,,' + this.firstBare }

  async final(serverFirst) {
    const attrs = {}
    for (const part of serverFirst.split(',')) attrs[part[0]] = part.slice(2)
    if (!attrs.r || attrs.r.indexOf(this.nonce) !== 0 || !attrs.s || !attrs.i) {
      throw new Error('SCRAM: the server answered with a bad nonce or salt')
    }
    const iterations = Number(attrs.i)
    const pw = await crypto.subtle.importKey('raw', encoder.encode(this.password), 'PBKDF2', false, ['deriveBits'])
    const salted = new Uint8Array(await crypto.subtle.deriveBits(
      { name: 'PBKDF2', hash: 'SHA-256', salt: fromBase64(attrs.s), iterations }, pw, 256))
    const clientKey = await hmac(salted, 'Client Key')
    const storedKey = new Uint8Array(await crypto.subtle.digest('SHA-256', clientKey))
    const withoutProof = 'c=biws,r=' + attrs.r
    const authMessage = this.firstBare + ',' + serverFirst + ',' + withoutProof
    const proof = xor(clientKey, await hmac(storedKey, authMessage))
    this.serverSignature = toBase64(await hmac(await hmac(salted, 'Server Key'), authMessage))
    return withoutProof + ',p=' + toBase64(proof)
  }

  check(serverFinal) {
    const v = serverFinal.split(',').filter((p) => p.slice(0, 2) === 'v=')[0]
    if (!v || v.slice(2) !== this.serverSignature) throw new Error('SCRAM: the server could not prove it knows the password')
  }
}

// ------------------------------------------------------------------ a connection

class Connection {
  constructor(config, options) {
    this.config = config
    this.options = options
    this.buffer = new Uint8Array(0)
    this.pos = 0                    // where the unread part of buffer starts
    this.closed = false
    this.parameters = {}
  }

  use(socket) {
    this.socket = socket
    // only the socket in use: startTls() resolves the plain one's closed as it takes over
    const gone = () => { if (this.socket === socket) this.closed = true }
    socket.closed.then(gone, gone)
    this.reader = socket.readable.getReader()
    this.writer = socket.writable.getWriter()
  }

  async open() {
    const c = this.config
    this.use(this.options.connect({ hostname: c.host, port: c.port }, { secureTransport: c.tls ? 'starttls' : 'off' }))
    if (c.tls) await this.startTls()

    const startup = new Writer().begin(null).int32(PROTOCOL)
      .cstr('user').cstr(c.user)
      .cstr('database').cstr(c.database)
      .cstr('application_name').cstr(this.options.applicationName)
      .cstr('client_encoding').cstr('UTF8')
      .bytes(new Uint8Array(1)).end()
    await this.send(startup.done())
    await this.authenticate()
    // parameters and the cancel key, up to the first ReadyForQuery
    for (;;) {
      const m = await this.next()
      if (m.type === 'Z') { this.status = String.fromCharCode(m.body[0]); return }
      if (m.type === 'S') { const r = new Reader(m.body); this.parameters[r.cstr()] = r.cstr() }
      else if (m.type === 'E') throw this.error(m)
    }
  }

  async authenticate() {
    let scram = null
    for (;;) {
      const m = await this.next()
      if (m.type === 'E') throw this.error(m)
      if (m.type !== 'R') throw new Error('postgres: expected authentication, got ' + m.type)
      const r = new Reader(m.body)
      const code = r.int32()
      if (code === 0) return
      if (code === 3) {
        // a cleartext password: only where TLS hides it
        if (!this.tls) throw new Error('postgres: the server asked for a cleartext password over a plain connection')
        await this.send(new Writer().begin('p').cstr(this.config.password).end().done())
      } else if (code === 10) {
        const mechanisms = []
        for (let s = r.cstr(); s; s = r.cstr()) mechanisms.push(s)
        if (mechanisms.indexOf('SCRAM-SHA-256') < 0) throw new Error('postgres: no supported SASL mechanism in ' + mechanisms.join(', '))
        scram = new Scram(this.config.password)
        const first = encoder.encode(scram.first())
        await this.send(new Writer().begin('p').cstr('SCRAM-SHA-256').int32(first.length).bytes(first).end().done())
      } else if (code === 11) {
        if (!scram) throw new Error('postgres: SASL continue without a start')
        const final = encoder.encode(await scram.final(decoder.decode(r.rest())))
        await this.send(new Writer().begin('p').bytes(final).end().done())
      } else if (code === 12) {
        scram.check(decoder.decode(r.rest()))
      } else {
        throw new Error('postgres: unsupported authentication method ' + code + (code === 5 ? ' (MD5)' : ''))
      }
    }
  }

  // SSLRequest: the server answers one byte, S to go on with TLS or N for none
  async startTls() {
    await this.send(new Writer().begin(null).int32(SSL_REQUEST).end().done())
    const answer = await this.reader.read()
    if (answer.done) throw new Error('postgres: the server closed the connection at SSLRequest')
    const b = answer.value
    if (b[0] === 78) throw new Error('postgres: the server does not support TLS (sslmode=' + this.config.sslmode + ')')
    if (b[0] !== 83) throw new Error('postgres: unexpected answer to SSLRequest')
    // anything after the S came before the handshake, so nothing vouches for it
    if (b.length > 1) throw new Error('postgres: the server sent data before the TLS handshake')
    this.reader.releaseLock()
    this.writer.releaseLock()
    this.use(this.socket.startTls({ expectedServerHostname: this.config.host, checkHostname: this.config.sslmode !== 'verify-ca' }))
    await this.socket.opened
    this.tls = true
  }

  send(bytes) { return this.writer.write(bytes) }

  // the next message: { type, body }
  // the next whole message already received, or null
  buffered() {
    for (;;) {
      const b = this.buffer, at = this.pos
      if (b.length - at < 5) return null
      const len = int32At(b, at + 1)
      if (b.length - at < len + 1) return null
      const type = String.fromCharCode(b[at])
      const body = b.subarray(at + 5, at + len + 1)
      this.pos = at + len + 1
      if (type !== 'N') return { type, body }                // notices are dropped
    }
  }

  async next() {
    for (;;) {
      const m = this.buffered()
      if (m) return m
      const chunk = await this.reader.read()
      if (chunk.done) { this.closed = true; throw new Error('postgres: the server closed the connection') }
      this.buffer = concat(this.pos < this.buffer.length ? this.buffer.subarray(this.pos) : new Uint8Array(0), chunk.value)
      this.pos = 0
    }
  }

  error(m) {
    const fields = {}
    const r = new Reader(m.body)
    for (let t = r.byte(); t; t = r.byte()) fields[String.fromCharCode(t)] = r.cstr()
    return new PostgresError(fields)
  }

  // one statement through the extended protocol: Parse, Bind, Describe, Execute, Sync
  async query(text, values) {
    const params = values.map(encodeValue)
    const w = new Writer()
    w.begin('P').cstr('').cstr(text).int16(0).end()
    w.begin('B').cstr('').cstr('').int16(0).int16(params.length)
    for (const p of params) {
      if (p === null) w.int32(-1)
      else { const b = encoder.encode(p); w.int32(b.length).bytes(b) }
    }
    w.int16(0).end()
    w.begin('D').byte(80).cstr('').end()                   // P: describe the portal
    w.begin('E').cstr('').int32(0).end()
    w.begin('S').end()
    await this.send(w.done())

    const rows = []
    let columns = []
    let error = null
    let command = ''
    let bytes = 0
    const { maxRows, maxResultBytes } = this.options
    // read to ReadyForQuery whatever happens, so the connection stays usable
    for (;;) {
      // an await per message costs on JerryScript: only wait when nothing is buffered
      const m = this.buffered() || await this.next()
      if (m.type === 'T') {
        const r = new Reader(m.body)
        const n = r.int16()
        columns = []
        for (let i = 0; i < n; i++) {
          const name = r.cstr()
          r.int32(); r.int16()
          const type = r.int32()
          r.int16(); r.int32(); r.int16()
          columns.push({ name, type })
        }
      } else if (m.type === 'D') {
        bytes += m.body.length
        if (error) continue
        if (rows.length >= maxRows || bytes > maxResultBytes) {
          error = new Error('postgres: the result is over ' + (rows.length >= maxRows ? maxRows + ' rows' : maxResultBytes + ' bytes'))
          rows.length = 0
          continue
        }
        const r = new Reader(m.body)
        const n = r.int16()
        const row = {}
        for (let i = 0; i < n; i++) {
          const len = r.int32()
          const col = columns[i]
          row[col.name] = len < 0 ? null : decodeValue(decoder.decode(r.take(len)), col.type, this.options)
        }
        rows.push(row)
      } else if (m.type === 'C') {
        command = new Reader(m.body).cstr()
      } else if (m.type === 'E') {
        if (!error) error = this.error(m)
      } else if (m.type === 'Z') {
        this.status = String.fromCharCode(m.body[0])
        break
      }
      // ParseComplete, BindComplete, NoData, EmptyQueryResponse: nothing to keep
    }
    if (error) throw error
    this.used = true
    const parts = command.split(' ')
    rows.command = parts[0]
    rows.count = parts.length > 1 ? Number(parts[parts.length - 1]) : 0
    rows.columns = columns.map((c) => c.name)
    return rows
  }

  async end() {
    if (this.closed) return
    this.closed = true
    try { await this.send(new Writer().begin('X').end().done()) } catch (e) { /* gone already */ }
    await this.socket.close()
  }
}

// ------------------------------------------------------------------ the client

function templateQuery(strings, values) {
  let text = strings[0]
  for (let i = 1; i < strings.length; i++) text += '$' + i + strings[i]
  return { text, values }
}

// Returns sql: a tagged template that runs one statement and resolves to its rows (an
// array of objects, with .command, .count and .columns), plus sql.query(text, values),
// sql.begin(fn) and sql.end(). Statements run one at a time, in the order they are asked
// for, on one connection opened on first use. A connection belongs to the request that
// opened it (isère closes it when the request has responded), so make sql per request,
// or call sql.end() before responding.
function postgres(url, options) {
  options = options || {}
  if (typeof options.connect !== 'function') throw new TypeError("postgres() needs { connect } from 'isere:sockets'")
  const config = parseUrl(url)
  const opts = {
    connect: options.connect,
    applicationName: options.applicationName || 'isere',
    maxRows: options.maxRows || 1000,
    maxResultBytes: options.maxResultBytes || 32 * 1024,
    bigint: !!options.bigint,
    park: typeof options.park === 'function' && typeof options.unpark === 'function' ? options.park : null,
    unpark: typeof options.unpark === 'function' ? options.unpark : null,
    idleMs: options.idleMs !== undefined ? options.idleMs : 300000,
  }
  // one parked connection per URL (user, password, host, database, sslmode)
  const key = 'pg ' + url
  let conn = null
  let opening = null
  let queue = Promise.resolve()

  async function connection() {
    if (conn && !conn.closed) return conn
    if (opts.park && !opening) {
      const socket = opts.unpark(key)
      if (socket) {
        const c = new Connection(config, opts)
        c.use(socket)
        c.reused = true
        c.tls = config.tls
        c.status = 'I'
        conn = c
        return c
      }
    }
    if (!opening) {
      const c = new Connection(config, opts)
      opening = c.open().then(() => { conn = c; opening = null; return c },
        (e) => { opening = null; c.end().catch(() => {}); throw e })
    }
    return opening
  }

  // runs fn(connection) after everything asked for before it. A parked connection the
  // server dropped meanwhile fails its first statement without an answer from the server:
  // that statement is run again, once, on a new connection.
  function exclusive(fn) {
    const run = () => connection().then((c) => fn(c).catch((e) => {
      if (!c.reused || c.used || e instanceof PostgresError) throw e
      c.closed = true
      conn = null
      return connection().then(fn)
    }))
    const p = queue.then(run, run)
    queue = p.then(() => {}, () => {})
    return p
  }

  function run(text, values) { return exclusive((c) => c.query(text, values)) }

  function sql(strings) {
    if (!Array.isArray(strings) || !Array.isArray(strings.raw)) {
      throw new TypeError('sql`...` is a template tag; use sql.query(text, values) for a string')
    }
    const q = templateQuery(strings, Array.prototype.slice.call(arguments, 1))
    return run(q.text, q.values)
  }

  sql.query = function (text, values) { return run(String(text), values || []) }

  // runs fn(tx) in a transaction: committed if it resolves, rolled back if it throws
  sql.begin = function (fn) {
    return exclusive(async (c) => {
      const tx = function (strings) {
        const q = templateQuery(strings, Array.prototype.slice.call(arguments, 1))
        return c.query(q.text, q.values)
      }
      tx.query = (text, values) => c.query(String(text), values || [])
      await c.query('begin', [])
      let result
      try {
        result = await fn(tx)
      } catch (e) {
        if (!c.closed) await c.query('rollback', []).catch(() => {})
        throw e
      }
      await c.query('commit', [])
      return result
    })
  }

  // closes the connection, or parks it (with park/unpark) when it is idle and outside a
  // transaction, for the next request's sql with this URL
  sql.end = function () {
    const p = queue.then(() => {
      const c = conn
      conn = null
      if (!c) return undefined
      if (opts.park && !c.closed && c.status === 'I' && c.buffer.length === c.pos) {
        try {
          c.reader.releaseLock()
          c.writer.releaseLock()
          opts.park(c.socket, key, { idleMs: opts.idleMs })
          c.closed = true
          return undefined
        } catch (e) {
          // couldn't park it (the server spoke or closed): close it below
        }
      }
      return c.end()
    })
    return p
  }

  return sql
}

export { postgres }
