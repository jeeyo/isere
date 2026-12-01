// connect() from 'cloudflare:sockets' against the test's server at ?host=&port=; ?mode= says what to do.
import { connect } from 'cloudflare:sockets'
import { connect as connect2 } from 'isere:sockets'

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
  if (mode === 'same') return connect === connect2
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
