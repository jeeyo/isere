// A Postgres client for isère apps, with the API of postgres.js
// (https://github.com/porsager/postgres, v3): an app that imports 'postgres' gets this file
// in its firmware (tools/bundle_app.cmake), and elsewhere the npm package.
//
//   import postgres from 'postgres'
//
//   const sql = postgres(env.DATABASE_URL)
//   const rows = await sql`select id, name from users where id = ${id}`
//   await sql`insert into users ${sql(user, 'name', 'age')}`
//   await sql.begin(async (sql) => { await sql`update ...`; await sql`insert ...` })
//   await sql.end()
//
// The wire protocol (v3) over a socket from 'isere:sockets'. Messages, rows, dates and
// SCRAM-SHA-256 are in C (include/pg.h), behind isere._pg. One connection per sql, opened on first use; sql.end() keeps an idle one for
// the next request (park) instead of closing it, which saves that request a TLS handshake and
// a login. Values always travel as parameters, never as SQL text.
//
// AGENTS.md lists what differs from postgres.js. Written for JerryScript: no optional
// chaining, nullish coalescing or class fields.
import { connect, park, unpark } from 'isere:sockets'

// isere._pg's operations (include/pg.h)
const pg = isere._pg
const MESSAGE = 0, QUERY = 1, NEXT = 2, ROWS = 3, COLUMNS = 4, STRINGS = 5, DATE_MS = 6, SCRAM = 7

const PROTOCOL = 196608   // 3.0
const SSL_REQUEST = 80877103
const PASSWORD = 112      // p: every answer to an authentication request

// sslmode, as libpq spells it, but stricter: require and verify-full both verify the chain
// against the CA bundle and the host's name; verify-ca, the chain only (for a server whose
// certificate names another host, e.g. a Kubernetes Service reached by IP)
const SSLMODES = { disable: false, require: true, 'verify-ca': true, 'verify-full': true }

// type OIDs whose text form becomes something other than a string
const BOOL = 16, BYTEA = 17, INT2 = 21, INT4 = 23, OID = 26, JSON_ = 114, FLOAT4 = 700, FLOAT8 = 701,
  DATE = 1082, TIMESTAMP = 1114, TIMESTAMPTZ = 1184, JSONB = 3802
// array types, by OID, and their elements'
const ARRAYS = {
  1000: BOOL, 1001: BYTEA, 1005: INT2, 1007: INT4, 1028: OID, 1016: 20, 1021: FLOAT4, 1022: FLOAT8,
  1009: 25, 1015: 1043, 1231: 1700, 2951: 2950, 199: JSON_, 3807: JSONB, 1182: DATE, 1115: TIMESTAMP,
  1185: TIMESTAMPTZ,
}

class PostgresError extends Error {
  constructor(fields) {
    super(fields.M || 'postgres error')
    this.name = 'PostgresError'
    this.severity_local = fields.S
    this.severity = fields.V || fields.S
    this.code = fields.C
    this.detail = fields.D
    this.hint = fields.H
    this.position = fields.P
    this.where = fields.W
    this.schema_name = fields.s
    this.table_name = fields.t
    this.column_name = fields.c
    this.data_type_name = fields.d
    this.constraint_name = fields.n
  }
}

// an error of the client's own, with postgres.js's code for it
function failure(code, message) {
  const e = new Error(message)
  e.code = code
  return e
}

// ------------------------------------------------------------------ values

// a value with the type the server should take it as (sql.json, sql.typed)
class Parameter {
  constructor(value, type) { this.value = value; this.type = type || 0 }
}

function encodeValue(v) {
  if (v === null || v === undefined) return null
  if (v instanceof Uint8Array) return '\\x' + v.toHex()
  if (v instanceof ArrayBuffer) return '\\x' + new Uint8Array(v).toHex()
  if (v instanceof Date) return v.toISOString()
  if (typeof v === 'boolean') return v ? 't' : 'f'
  if (Array.isArray(v)) return encodeArray(v)
  if (typeof v === 'object') return JSON.stringify(v)
  return String(v)
}

// {1,2,{"a","b"}}: an array in Postgres' own notation, every element quoted
function encodeArray(xs) {
  return '{' + xs.map((x) => {
    if (x === null || x === undefined) return 'null'
    if (Array.isArray(x)) return encodeArray(x)
    return '"' + encodeValue(x).replace(/\\/g, '\\\\').replace(/"/g, '\\"') + '"'
  }).join(',') + '}'
}

function decodeArray(s, decode) {
  let i = s.indexOf('{')              // after the bounds, if it has any: [0:1]={1,2}
  const list = () => {
    const out = []
    i++
    while (i < s.length) {
      if (s[i] === '}') { i++; break }
      if (s[i] === ',') { i++; continue }
      if (s[i] === '{') { out.push(list()); continue }
      let v = ''
      if (s[i] === '"') {
        for (i++; i < s.length && s[i] !== '"'; i++) {
          if (s[i] === '\\') i++
          v += s[i]
        }
        i++
        out.push(decode(v))
      } else {
        while (i < s.length && s[i] !== ',' && s[i] !== '}') v += s[i++]
        out.push(v === 'NULL' ? null : decode(v))
      }
    }
    return out
  }
  return list()
}

// What JS makes of a type's text, or undefined when C has made all of it (isere_pg_kind) or
// it stays text. element: inside an array, where C has only made text.
function decoder(type, parsers, element) {
  if (parsers[type]) return parsers[type]
  switch (type) {
    case JSON_: case JSONB: return JSON.parse
    // to the millisecond; without an offset it is UTC. What a Date can't hold (infinity,
    // BC) becomes an invalid one, as in postgres.js.
    case DATE: case TIMESTAMP: case TIMESTAMPTZ: return (text) => new Date(pg(DATE_MS, text))
  }
  if (element) {
    switch (type) {
      case BOOL: return (text) => text === 't'
      case INT2: case INT4: case OID: case FLOAT4: case FLOAT8: return Number
      case BYTEA: return (text) => Uint8Array.fromHex(text.slice(2))
    }
    return (text) => text
  }
  if (ARRAYS[type]) {
    const each = decoder(ARRAYS[type], parsers, true)
    return (text) => decodeArray(text, each)
  }
  return undefined
}

// postgres://user:password@host:port/database?sslmode=..., with the options over it
function parseConfig(url, options) {
  let m = []
  const params = {}
  if (url) {
    m = /^postgres(?:ql)?:\/\/(?:([^:@/]*)(?::([^@/]*))?@)?([^:/?]+)(?::(\d+))?(?:\/([^?]*))?(?:\?(.*))?$/.exec(String(url))
    if (!m) throw new TypeError('not a postgres:// URL')
    for (const pair of (m[6] || '').split('&')) {
      const eq = pair.indexOf('=')
      if (eq > 0) params[decodeURIComponent(pair.slice(0, eq))] = decodeURIComponent(pair.slice(eq + 1))
    }
  }
  const part = (i) => m[i] ? decodeURIComponent(m[i]) : ''
  const host = options.host || options.hostname || m[3] || 'localhost'
  const user = options.username || options.user || part(1) || 'postgres'
  let ssl = options.ssl !== undefined ? options.ssl : params.sslmode || params.ssl
  if (ssl === undefined) ssl = host !== 'localhost' && host !== '127.0.0.1'
  if (ssl === true || ssl === 'true') ssl = 'require'
  if (ssl === false || ssl === 'false') ssl = 'disable'
  if (typeof ssl !== 'string' || !(ssl in SSLMODES)) {
    throw new TypeError('ssl (or sslmode) must be true, false, disable, require, verify-ca or verify-full')
  }
  return {
    user,
    sslmode: ssl,
    tls: SSLMODES[ssl],
    password: options.password || options.pass || part(2),
    host,
    port: Number(options.port || m[4] || 5432),
    database: options.database || options.db || part(5) || user,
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
    this.use(connect({ hostname: c.host, port: c.port }, { secureTransport: c.tls ? 'starttls' : 'off' }))
    if (c.tls) await this.startTls()

    const startup = [MESSAGE, 0, PROTOCOL, 'user', c.user, 'database', c.database, 'client_encoding', 'UTF8', 'DateStyle', 'ISO']
    for (const name of Object.keys(this.options.connection)) startup.push(name, String(this.options.connection[name]))
    startup.push('')
    await this.send(pg.apply(null, startup))
    await this.authenticate()
    // parameters and the cancel key, up to the first ReadyForQuery
    for (;;) {
      const type = await this.next()
      if (type === 'Z') return
      if (type === 'E') throw this.error()
    }
  }

  async authenticate() {
    let nonce = ''
    let verifier = ''
    let proven = false
    for (;;) {
      const type = await this.next()
      if (type === 'E') throw this.error()
      if (type !== 'R') throw new Error('postgres: expected authentication, got ' + type)
      const code = this.buffer[this.at + 3]
      const text = () => new TextDecoder().decode(this.buffer.subarray(this.at + 4, this.pos))
      if (code === 0) {
        // a server that asked for SCRAM has to prove it knows the password before going on
        if (nonce && !proven) throw failure('SASL_SIGNATURE_MISMATCH', 'SCRAM: the server ended the login without its proof')
        return
      }
      if (code === 3) {
        // a cleartext password: only where TLS hides it
        if (!this.tls) throw new Error('postgres: the server asked for a cleartext password over a plain connection')
        await this.send(pg(MESSAGE, PASSWORD, this.config.password || ''))
      } else if (code === 10) {
        const mechanisms = pg(STRINGS, this.buffer, this.at + 4, this.pos)
        if (mechanisms.indexOf('SCRAM-SHA-256') < 0) throw new Error('postgres: no supported SASL mechanism in ' + mechanisms.join(', '))
        nonce = crypto.getRandomValues(new Uint8Array(18)).toBase64()
        const first = new TextEncoder().encode('n,,n=,r=' + nonce)
        await this.send(pg(MESSAGE, PASSWORD, 'SCRAM-SHA-256', first.length, first))
      } else if (code === 11 && nonce) {
        const answer = pg(SCRAM, this.config.password || '', nonce, text())
        verifier = answer[1]
        await this.send(pg(MESSAGE, PASSWORD, new TextEncoder().encode(answer[0])))
      } else if (code === 12) {
        if (!verifier || text().split(',')[0] !== verifier) throw failure('SASL_SIGNATURE_MISMATCH', 'SCRAM: the server could not prove it knows the password')
        proven = true
      } else {
        throw failure('AUTH_TYPE_NOT_IMPLEMENTED', 'postgres: unsupported authentication method ' + code + (code === 5 ? ' (MD5)' : ''))
      }
    }
  }

  // SSLRequest: the server answers one byte, S to go on with TLS or N for none
  async startTls() {
    await this.send(pg(MESSAGE, 0, SSL_REQUEST))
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

  // Moves to the next message that is all there and returns its type, or ''. Its body is
  // buffer[at..pos]. Notices are dropped.
  buffered() {
    for (;;) {
      const start = this.pos
      const end = pg(NEXT, this.buffer, start)
      if (!end) return ''
      this.at = start + 5
      this.pos = end
      const type = String.fromCharCode(this.buffer[start])
      if (type === 'Z') this.status = String.fromCharCode(this.buffer[this.at])
      if (type !== 'N') return type
    }
  }

  async next() {
    for (;;) {
      const type = this.buffered()
      if (type) return type
      const chunk = await this.reader.read()
      if (chunk.done) { this.closed = true; throw failure('CONNECTION_CLOSED', 'postgres: the server closed the connection') }
      const rest = this.buffer.length - this.pos
      if (rest === 0) this.buffer = chunk.value
      else {
        const b = new Uint8Array(rest + chunk.value.length)
        b.set(this.buffer.subarray(this.pos))
        b.set(chunk.value, rest)
        this.buffer = b
      }
      this.pos = 0
    }
  }

  // the ErrorResponse at this.at
  error() {
    const fields = {}
    for (const s of pg(STRINGS, this.buffer, this.at, this.pos)) fields[s[0]] = s.slice(1)
    return new PostgresError(fields)
  }

  // Runs text and resolves to its rows. By default one statement with its parameters, through
  // the extended protocol: Parse, Bind, Describe, Execute, Sync. simple: the simple protocol,
  // any number of statements and no parameters; several results come as an array of them.
  // arrays: each row as an array of values.
  async query(text, params, simple, arrays) {
    if (simple && params.length) throw new TypeError('a simple query takes no parameters')
    const message = simple ? pg(MESSAGE, 81, text) : pg(QUERY, text, params)        // Q
    this.status = ''                // until ReadyForQuery
    try {
      await this.send(message)
      return await this.results(text, simple, arrays)
    } catch (e) {
      // broken off in the middle: what is left of the answer must not reach another query
      if (!this.status) this.end().catch(() => {})
      throw e
    }
  }

  async results(text, simple, arrays) {
    const results = []
    let rows = []
    let columns = []
    let names = []
    let types = []                  // for C, 0 where an app's own parser takes the text
    let error = null
    let count = 0
    let bytes = 0
    const { max_rows, max_result_bytes, parsers } = this.options
    // read to ReadyForQuery whatever happens, so the connection stays usable
    for (;;) {
      // an await per message costs on JerryScript: only wait when nothing is buffered
      const type = this.buffered() || await this.next()
      if (type !== 'E') this.used = true          // the server has begun to answer
      if (type === 'T') {
        columns = pg(COLUMNS, this.buffer, this.at, this.pos)
        names = columns.map((c) => c.name)
        types = columns.map((c) => parsers[c.type] ? 0 : c.type)
      } else if (type === 'D') {
        if (error) continue
        // this row and all that follow it in the buffer
        const start = this.at - 5
        const before = rows.length
        this.pos = pg(ROWS, this.buffer, start, names, types, rows, arrays)
        count += rows.length - before
        bytes += this.pos - start
        if (count > max_rows || bytes > max_result_bytes) {
          error = failure('RESULT_TOO_LARGE', 'postgres: the result is over ' +
            (count > max_rows ? max_rows + ' rows (max_rows)' : max_result_bytes + ' bytes (max_result_bytes)'))
          rows = []
          results.length = 0
        }
      } else if (type === 'C') {
        // a value its parser rejects fails the query, not the connection
        try {
          columns.forEach((c, i) => {
            const decode = decoder(c.type, parsers, false)
            const key = arrays ? i : c.name
            // of columns with the same name, a row has the last
            if (decode && (arrays || names.lastIndexOf(key) === i)) for (const row of rows) if (row[key] !== null) row[key] = decode(row[key])
          })
        } catch (e) {
          if (!error) error = e
        }
        // "SELECT 3", "INSERT 0 2", "CREATE TABLE"
        const tag = /^(.*?)(?:(?: \d+)? (\d+))?$/.exec(pg(STRINGS, this.buffer, this.at, this.pos)[0])
        rows.command = tag[1]
        rows.count = tag[2] !== undefined ? Number(tag[2]) : null
        rows.columns = columns
        results.push(rows)
        rows = []
        columns = []
        names = []
      } else if (type === 'E') {
        if (!error) {
          error = this.error()
          Object.defineProperty(error, 'query', { value: text })
        }
      } else if (type === 'G' || type === 'W') {
        // COPY from the client: refuse it, or both sides would wait. The extended protocol's
        // Sync was dropped while the server was in copy mode, so it needs another.
        await this.send(pg(MESSAGE, 102, 'isere has no COPY'))                       // f
        if (!simple) await this.send(pg(MESSAGE, 83))                                // S
      } else if (type === 'Z') break
      // ParseComplete, BindComplete, NoData, EmptyQueryResponse: nothing to keep
    }
    if (error) throw error
    if (results.length > 1) return results
    if (results.length === 1) return results[0]
    rows.command = ''
    rows.count = null
    rows.columns = columns
    return rows
  }

  async end() {
    if (this.closed) return
    this.closed = true
    try { await this.send(pg(MESSAGE, 88)) } catch (e) { /* gone already */ }
    await this.socket.close()
  }
}

// ------------------------------------------------------------------ building a query

// what sql('name') and sql(object) return: only good inside sql`...`
class Helper {
  constructor(first, rest) { this.first = first; this.rest = rest }
  then() { throw failure('NOT_TAGGED_CALL', 'sql() is for use inside sql`...`; call sql as a template tag, or sql.unsafe(text)') }
}

// app.users -> "app"."users"
function identifier(name) { return '"' + String(name).replace(/"/g, '""').replace(/\./g, '"."') + '"' }

// the word before a helper that says what it stands for: the last of these in the text
const KEYWORD = /(?:^|[\s(])(values|in|select|as|returning|update|insert|\()(?=$|[\s(])/gi

// builds a query's text, and the parameters it refers to as $1, $2...: a value, its type, a value...
class Builder {
  constructor(options) { this.options = options; this.params = [] }

  param(v) {
    let type = 0
    if (v instanceof Parameter) { type = v.type; v = v.value }
    if (v === undefined) {
      if (this.options.undefined === undefined) throw failure('UNDEFINED_VALUE', 'undefined is not a value: use null, or { transform: { undefined: null } }')
      v = this.options.undefined
    }
    this.params.push(encodeValue(v), type)
    return '$' + this.params.length / 2
  }

  value(v, before) {
    if (v instanceof Query) return this.query(v)
    if (v instanceof Helper) return this.helper(v, before)
    if (Array.isArray(v) && v[0] instanceof Query) return v.map((q) => this.value(q, '')).join(' ')
    return this.param(v)
  }

  query(q) {
    if (q.args === null) {                                  // sql.unsafe(text, values)
      if (q.values_.length && this.params.length) throw new TypeError('sql.unsafe() with values can\'t be nested')
      for (const v of q.values_) this.param(v)
      return q.strings[0]
    }
    let text = q.strings[0]
    for (let i = 1; i < q.strings.length; i++) text += this.value(q.args[i - 1], text) + q.strings[i]
    return text
  }

  rows(rows, columns) {
    return rows.map((row) => '(' + columns.map((c) => this.value(row[c], 'values')).join(',') + ')').join(',')
  }

  // sql('name'), sql(['a', 'b']), sql(object, ...columns), sql([objects], ...columns)
  helper(h, before) {
    const first = h.first
    if (typeof first === 'string' && !h.rest.length) return identifier(first)
    let word = ''
    KEYWORD.lastIndex = 0
    for (let m = KEYWORD.exec(before); m; m = KEYWORD.exec(before)) word = m[1].toLowerCase()
    const rest = [].concat.apply([], h.rest)                // columns, as arguments or an array
    const names = (row) => rest.length ? rest : Object.keys(row)
    switch (word) {
      case 'insert': {
        const rows = Array.isArray(first) ? first : [first]
        if (!rows.length) throw new TypeError('nothing to insert')
        const columns = names(rows[0])
        return '(' + columns.map(identifier).join(',') + ')values' + this.rows(rows, columns)
      }
      case 'update':
        return names(first).map((c) => identifier(c) + '=' + this.value(first[c], 'values')).join(',')
      case 'values': case 'in': {
        if (Array.isArray(first) && !first.length) return '(null)'          // in (): nothing matches
        const rows = Array.isArray(first) && Array.isArray(first[0]) ? first : [first]
        return this.rows(rows, names(rows[0]))
      }
    }
    if (typeof first === 'string') return [first].concat(rest).map(identifier).join(',')
    if (Array.isArray(first)) return first.map(identifier).join(',')
    if (!word) throw new TypeError('sql(object) needs insert, update, values, in or select before it')
    return names(first).map((c) => this.value(first[c], 'values') + ' as ' + identifier(c)).join(',')
  }
}

// What sql`...` returns. It is lazy: it runs once something waits for it (await, then) or
// execute() is called, and one that nothing waits for is a fragment for another query.
class Query {
  constructor(scope, strings, args, values, simple) {
    this.scope = scope
    this.strings = strings
    this.args = args
    this.values_ = values
    this.simple_ = simple
    this.arrays = false
    this.promise = null
  }
  run() {
    if (this.promise === null) {
      try {
        const b = new Builder(this.scope.options)
        const text = b.query(this)
        this.promise = this.scope.exclusive((c) => c.query(text, b.params, this.simple_, this.arrays))
      } catch (e) {
        this.promise = Promise.reject(e)
      }
    }
    return this.promise
  }
  then(ok, failed) { return this.run().then(ok, failed) }
  catch(failed) { return this.run().catch(failed) }
  finally(fn) { return this.run().finally(fn) }
  execute() { this.run(); return this }
  simple() { this.simple_ = true; return this }
  values() { this.arrays = true; return this }
}

// ------------------------------------------------------------------ the client

// runs functions one at a time, in the order they were asked for
class Queue {
  constructor() { this.last = Promise.resolve() }
  add(fn) {
    const p = this.last.then(fn)
    this.last = p.then(() => {}, () => {})
    return p
  }
}

// sql for a scope: { options, exclusive(fn) }, which calls fn(connection) when it is free
function tag(scope) {
  const sql = function (first) {
    const rest = Array.prototype.slice.call(arguments, 1)
    return first && Array.isArray(first.raw) ? new Query(scope, first, rest, [], false) : new Helper(first, rest)
  }
  sql.unsafe = function (text, values, options) {
    if (values !== undefined && !Array.isArray(values)) { options = values; values = [] }
    values = values || []
    const simple = options && options.simple !== undefined ? !!options.simple : values.length === 0
    return new Query(scope, [String(text)], null, values, simple)
  }
  sql.json = (value) => new Parameter(JSON.stringify(value), JSONB)
  sql.array = (value, type) => new Parameter(value, type)
  sql.typed = (value, type) => new Parameter(value, type)
  for (const name of Object.keys(scope.options.types)) {
    const t = scope.options.types[name]
    sql.typed[name] = (v) => new Parameter(t.serialize ? t.serialize(v) : v, t.to)
  }
  sql.types = sql.typed
  return sql
}

// postgres(url, options), or postgres(options)
function postgres(url, options) {
  if (url && typeof url === 'object' && !(url instanceof URL)) { options = url; url = null }
  options = options || {}
  const config = parseConfig(url, options)
  const types = options.types || {}
  const parsers = {}
  for (const name of Object.keys(types)) {
    if (types[name].parse) for (const oid of [].concat(types[name].from)) parsers[oid] = types[name].parse
  }
  const opts = {
    types,
    parsers,
    connection: Object.assign({ application_name: 'isere' }, options.connection),
    undefined: options.transform ? options.transform.undefined : undefined,
    max_rows: options.max_rows || 1000,
    max_result_bytes: options.max_result_bytes || 16 * 1024,
  }
  const parking = options.park !== false
  const idleMs = (options.idle_timeout !== undefined && options.idle_timeout !== null ? options.idle_timeout : 300) * 1000
  // one parked connection per server, login and startup parameters
  const key = ['pg', config.user, config.password, config.host, config.port, config.database, config.sslmode]
    .concat(Object.keys(opts.connection).map((k) => k + '=' + opts.connection[k])).join('\n')
  const queue = new Queue()
  let conn = null
  let ending = null

  async function connection() {
    if (conn && !conn.closed) return conn
    const c = new Connection(config, opts)
    const socket = parking ? unpark(key) : null
    if (socket) {
      c.use(socket)
      c.reused = true
      c.tls = config.tls
      c.status = 'I'
    } else {
      try {
        await c.open()
      } catch (e) {
        c.end().catch(() => {})
        throw e
      }
    }
    conn = c
    return c
  }

  // A parked connection the server dropped meanwhile fails its first statement without an
  // answer from the server: that statement is run again, once, on a new connection.
  function exclusive(fn) {
    if (ending) return Promise.reject(failure('CONNECTION_ENDED', 'postgres: sql.end() was called'))
    return queue.add(async () => {
      const c = await connection()
      try {
        return await fn(c)
      } catch (e) {
        if (!c.reused || c.used || e instanceof TypeError) throw e
        c.closed = true
        conn = null
        return fn(await connection())
      }
    })
  }

  const sql = tag({ options: opts, exclusive })

  // Runs fn(sql) in a transaction: committed if it resolves, rolled back if it throws. fn may
  // return an array of queries. Its sql has savepoint([name], fn) too.
  sql.begin = function (mode, fn) {
    if (typeof mode === 'function') { fn = mode; mode = '' }
    return exclusive(async (c) => {
      await c.query('begin ' + String(mode).replace(/[^a-z ]/ig, ''), [], true)
      const inside = new Queue()
      let over = false
      let failed = null
      let savepoints = 0
      const tx = tag({
        options: opts,
        exclusive(run) {
          if (over) return Promise.reject(failure('UNSAFE_TRANSACTION', 'postgres: the transaction is over'))
          return inside.add(() => run(c).catch((e) => { failed = failed || e; throw e }))
        },
      })
      const call = (f) => {
        const out = f(tx)
        return Array.isArray(out) ? Promise.all(out) : out
      }
      tx.savepoint = async function (name, f) {
        if (typeof name === 'function') { f = name; name = '' }
        const point = identifier('s' + (++savepoints) + (name ? '_' + name : ''))
        await tx.unsafe('savepoint ' + point)
        try {
          return await call(f)
        } catch (e) {
          await tx.unsafe('rollback to ' + point)
          throw e
        }
      }
      let result
      try {
        result = await call(fn)
      } catch (e) {
        over = true
        await inside.last
        if (!c.closed) await c.query('rollback', [], true).catch(() => {})
        throw e
      }
      over = true
      await inside.last
      // a transaction with a failed statement, even one fn caught, only rolls back
      const end = await c.query('commit', [], true)
      if (end.command === 'ROLLBACK') throw failed || failure('UNSAFE_TRANSACTION', 'postgres: the transaction was rolled back')
      return result
    })
  }

  // Ends sql once the queries asked for are done: its connection is parked for the next
  // request's sql when it is idle and outside a transaction, and closed otherwise.
  sql.end = function () {
    if (!ending) {
      ending = queue.add(() => {
        const c = conn
        conn = null
        if (!c) return undefined
        if (parking && !c.closed && c.status === 'I' && c.buffer.length === c.pos) {
          try {
            c.reader.releaseLock()
            c.writer.releaseLock()
            park(c.socket, key, { idleMs })
            c.closed = true
            return undefined
          } catch (e) {
            // couldn't park it (the server spoke or closed): close it below
          }
        }
        return c.end()
      })
    }
    return ending
  }

  return sql
}

postgres.PostgresError = PostgresError
// { types: { bigint: postgres.BigInt } } makes int8 a BigInt instead of a string
postgres.BigInt = { to: 20, from: [20], parse: (x) => BigInt(x), serialize: (x) => String(x) }

export default postgres
