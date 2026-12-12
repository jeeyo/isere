// connect() from 'isere:sockets' against the test's server at ?host=&port=; ?mode= says what to do.
import { connect, park, unpark } from 'isere:sockets'

const text = (chunks) => new TextDecoder().decode(chunks.reduce((a, b) => { const c = new Uint8Array(a.length + b.length); c.set(a); c.set(b, a.length); return c }, new Uint8Array(0)))

async function readAll(reader, want) {
  const chunks = []
  let n = 0
  while (want === undefined || n < want) {
    const { value, done } = await reader.read()
    if (done) break
    chunks.push(value)
    n += value.length
  }
  return chunks
}

async function run(q) {
  const address = { hostname: q.get('host'), port: Number(q.get('port')) }
  const mode = q.get('mode')
  if (mode === 'limit') {
    const open = []
    try {
      for (let i = 0; i < 64; i++) open.push(connect(address))
    } catch (e) {
      return { opened: open.length, error: e.name, message: e.message }
    } finally {
      open.forEach((s) => s.close())
    }
    return { opened: open.length }
  }
  if (mode === 'tls') {
    const socket = connect(address, { secureTransport: 'on' })
    const writer = socket.writable.getWriter()
    const reader = socket.readable.getReader()
    await writer.write('hello')
    const got = text(await readAll(reader, 5))
    await socket.close()
    return got
  }
  if (mode === 'starttls' || mode === 'starttls-wronghost') {
    const plain = connect(address, { secureTransport: 'starttls' })
    const w = plain.writable.getWriter()
    const r = plain.readable.getReader()
    await w.write('STARTTLS\n')
    const ok = text(await readAll(r, 3))
    const secure = mode === 'starttls' ? plain.startTls() : plain.startTls({ expectedServerHostname: 'wrong.example' })
    try {
      await secure.opened
    } catch (e) {
      return { ok, error: e.name, message: e.message }
    }
    const writer = secure.writable.getWriter()
    const reader = secure.readable.getReader()
    await writer.write('hello')
    const got = text(await readAll(reader, 5))
    await secure.close()
    return { ok, got }
  }
  if (mode === 'starttls-misuse') {
    const out = {}
    const notStarttls = connect(address)
    await notStarttls.opened
    try { notStarttls.startTls(); out.withoutOption = 'no error' } catch (e) { out.withoutOption = e.name }
    notStarttls.close()
    const plain = connect(address, { secureTransport: 'starttls' })
    const w = plain.writable.getWriter()
    const r = plain.readable.getReader()
    await w.write('STARTTLS\n')
    await readAll(r, 3)
    const secure = plain.startTls()
    try { await w.write('x'); out.oldWrite = 'no error' } catch (e) { out.oldWrite = e.name }
    try { await r.read(); out.oldRead = 'no error' } catch (e) { out.oldRead = e.name }
    try { plain.startTls(); out.twice = 'no error' } catch (e) { out.twice = e.name }
    await secure.opened
    await secure.close()
    return out
  }
  if (mode === 'unpark') {
    const s = unpark(q.get('key'))
    if (s === null) return null
    const reader = s.readable.getReader()
    await s.writable.getWriter().write('again')
    const got = text(await readAll(reader, 5))
    await s.close()
    return got
  }
  const socket = connect(mode === 'string' ? address.hostname + ':' + address.port : address)
  if (mode === 'refused') {
    try { await socket.opened; return 'opened' } catch (e) { return { error: e.name, message: e.message } }
  }
  const writer = socket.writable.getWriter()
  const reader = socket.readable.getReader()
  if (mode === 'echo' || mode === 'string') {
    await writer.write('hello')            // before opened resolves: queued until it does
    await socket.opened
    const got = text(await readAll(reader, 5))
    await socket.close()
    return got
  }
  if (mode === 'big') {
    const n = Number(q.get('n'))
    const out = new Uint8Array(n)
    for (let i = 0; i < n; i++) out[i] = i % 251
    const reading = readAll(reader, n)
    await writer.write(out)
    const chunks = await reading
    let ok = true, total = 0
    for (const c of chunks) for (let i = 0; i < c.length; i++, total++) if (c[i] !== total % 251) ok = false
    await socket.close()
    return { total, ok, reads: chunks.length }
  }
  if (mode === 'peer-close') {
    const got = text(await readAll(reader))       // until the server closes
    await socket.closed
    return { got, done: (await reader.read()).done }
  }
  if (mode === 'leave-open') {
    await writer.write('left open')
    return 'responded'                            // isère closes it once this response is out
  }
  if (mode === 'park') {
    await writer.write('park-me')
    const got = text(await readAll(reader, 7))
    park(socket, q.get('key'), q.get('idle') !== null ? { idleMs: Number(q.get('idle')) } : undefined)
    try { await writer.write('x'); return 'wrote after park' } catch (e) { return got + ', then ' + e.name }
  }
  if (mode === 'close-then-write') {
    await socket.opened
    await socket.close()
    try { await writer.write('x'); return 'wrote' } catch (e) { return { error: e.name } }
  }
  throw new TypeError('unknown mode ' + mode)
}

export default {
  async fetch(request) {
    try {
      return Response.json({ result: await run(new URL(request.url).searchParams) })
    } catch (e) {
      return Response.json({ error: e.name, message: String(e.message) })
    }
  },
}
