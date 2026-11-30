// crypto.subtle HMAC and PBKDF2: POST a JSON case, get the result (hex) or the error's name.
const hex = (buf) => Array.from(new Uint8Array(buf), (b) => b.toString(16).padStart(2, '0')).join('')
const bytes = (s) => {
  const out = new Uint8Array(s.length / 2)
  for (let i = 0; i < out.length; i++) out[i] = parseInt(s.substr(i * 2, 2), 16)
  return out
}

async function run(c) {
  if (c.op === 'sign') {
    const key = await crypto.subtle.importKey('raw', bytes(c.key), { name: 'HMAC', hash: c.hash }, false, c.usages || ['sign'])
    return hex(await crypto.subtle.sign('HMAC', key, bytes(c.data)))
  }
  if (c.op === 'verify') {
    const key = await crypto.subtle.importKey('raw', bytes(c.key), { name: 'HMAC', hash: c.hash }, false, ['verify'])
    return await crypto.subtle.verify('HMAC', key, bytes(c.signature), bytes(c.data))
  }
  if (c.op === 'pbkdf2') {
    const key = await crypto.subtle.importKey('raw', bytes(c.password), 'PBKDF2', !!c.extractable, c.usages || ['deriveBits'])
    const bits = await crypto.subtle.deriveBits({ name: 'PBKDF2', hash: c.hash, salt: bytes(c.salt), iterations: c.iterations }, key, c.bits)
    return hex(bits)
  }
  if (c.op === 'key') {
    const key = await crypto.subtle.importKey('raw', bytes(c.key), { name: 'HMAC', hash: c.hash }, true, ['sign'])
    return { type: key.type, algorithm: key.algorithm, extractable: key.extractable, usages: key.usages }
  }
  throw new TypeError('unknown op ' + c.op)
}

export default {
  async fetch(request) {
    try {
      return Response.json({ result: await run(await request.json()) })
    } catch (e) {
      return Response.json({ error: e.name, message: String(e.message) })
    }
  },
}
