// Compiled, never run (tools/types.sh): what types/globals.d.ts accepts, and, on the lines
// marked as expected errors, what it must not, because isère doesn't have it.

const handler: ExportedHandler<{ greeting: string }> = {
  async fetch(request, env, ctx) {
    const url = new URL(request.url)
    const greeting: string = env.greeting
    const name: string | null = url.searchParams.get('name')
    ctx.waitUntil(Promise.resolve())
    if (request.method === 'POST') return new Response(await request.arrayBuffer())
    if (name) return greeting + name
    return Response.json({ ok: true }, { status: 201, headers: { 'x-a': 'b', 'x-left-out': undefined } })
  },
}
const cronOnly: ExportedHandler = {
  async scheduled(controller, env, ctx) {
    ctx.waitUntil(fetch(`https://example.com/${controller.scheduledTime}`))
    if (controller.cron === '0 0 * * *') controller.noRetry()
    // @ts-expect-error a controller has no request
    controller.request
  },
}
// @ts-expect-error a handler answers with a Response or a string
const wrong: ExportedHandler = { fetch: () => ({ hello: 'world' }) }

async function http() {
  const res = await fetch('https://example.com', { method: 'POST', body: new Uint8Array(1), headers: [['a', 'b']] })
  const body: { id: number } = await res.json<{ id: number }>()
  for (const [name, value] of res.headers) console.log(name.length, value.length, body)
  // @ts-expect-error may be null
  res.headers.get('x').length
  // @ts-expect-error no streams
  res.body
  // @ts-expect-error
  res.clone()
  // @ts-expect-error
  await res.formData()
  // @ts-expect-error
  Response.redirect('/')
  // @ts-expect-error no AbortSignal
  await fetch('/', { signal: null })
  // @ts-expect-error
  new URL('http://a').searchParams.append('a', 'b')
  // @ts-expect-error derived from host
  new URL('http://a').port = '1'
}

async function keys(jwk: JsonWebKey, data: Uint8Array) {
  const rsa = await crypto.subtle.importKey('jwk', jwk, { name: 'RSASSA-PKCS1-v1_5', hash: 'SHA-256' }, false, ['verify'])
  const ec = await crypto.subtle.importKey('jwk', jwk, { name: 'ECDSA', namedCurve: 'P-256' }, false, ['verify'])
  const hmac = await crypto.subtle.importKey('raw', data, { name: 'HMAC', hash: 'SHA-256' }, false, ['sign', 'verify'])
  const password = await crypto.subtle.importKey('raw', data, 'PBKDF2', false, ['deriveBits'])
  const ok: boolean = await crypto.subtle.verify({ name: 'ECDSA', hash: 'SHA-256' }, ec, data, data)
  await crypto.subtle.verify('RSASSA-PKCS1-v1_5', rsa, data, data)
  const mac: ArrayBuffer = await crypto.subtle.sign('HMAC', hmac, data)
  await crypto.subtle.deriveBits({ name: 'PBKDF2', hash: 'SHA-256', salt: data, iterations: 4096 }, password, 256)
  await crypto.subtle.digest('SHA-512', mac)
  const random: Uint8Array = crypto.getRandomValues(new Uint8Array(16))
  // @ts-expect-error only HMAC signs
  await crypto.subtle.sign('ECDSA', ec, data)
  // @ts-expect-error
  await crypto.subtle.generateKey({ name: 'HMAC', hash: 'SHA-256' }, true, ['sign'])
  // @ts-expect-error
  await crypto.subtle.importKey('spki', data, { name: 'ECDSA', namedCurve: 'P-256' }, false, ['verify'])
  // @ts-expect-error
  crypto.randomUUID()
  return [ok, random]
}

function bytes() {
  const b = Uint8Array.fromBase64('aGk', { alphabet: 'base64url' })
  const s: string = b.toHex() + b.toBase64({ omitPadding: true }) + new TextDecoder().decode(b) + btoa(atob('aGk='))
  // @ts-expect-error UTF-8 only
  new TextDecoder('latin1')
  // @ts-expect-error not on JerryScript
  b.setFromHex('00')
  return s
}

function sockets() {
  const [client, server] = Object.values(new WebSocketPair())
  server.accept()
  server.addEventListener('message', (event) => {
    if (typeof event.data === 'string') server.send(event.data.toUpperCase())
    else server.send(new Uint8Array(event.data))
  })
  server.addEventListener('close', ({ code, reason, wasClean }) => console.log(code.toFixed(), reason.length, wasClean))
  if (server.readyState === WebSocket.OPEN) server.close(4000, 'bye')
  // @ts-expect-error no outgoing WebSockets
  new WebSocket('wss://example.com')
  return new Response(null, { status: 101, webSocket: client })
}

function assets() {
  // @ts-expect-error may be null
  isere.asset('table.bin').read(0, 4)
  const table = isere.asset('table.bin')
  return table === null ? 0 : table.read(0, 4)[0] + table.text().length + table.byteLength
}

function timers() {
  const id: number = setTimeout((a: string, b: number) => console.log(a, b), 10, 'a', 1)
  clearTimeout(id)
  queueMicrotask(() => console.log(performance.now()))
}

function language() {
  // on both engines
  const some = ['a'].at(-1) + 'aa'.replaceAll('a', 'b') + Object.hasOwn({}, 'a')
  // @ts-expect-error QuickJS only
  ;['a'].findLast((x) => x === 'a')
  // @ts-expect-error QuickJS only
  ;['a'].toSorted()
  // @ts-expect-error
  process.env
  // @ts-expect-error
  Buffer.from('')
  // @ts-expect-error
  localStorage
  // @ts-expect-error
  structuredClone({})
  return some
}

export { handler, wrong, http, keys, bytes, sockets, assets, timers, language }
