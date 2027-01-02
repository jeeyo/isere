// Overlay for examples/jwks/app with just the routes tools/bench.mjs exercises.
import verify from './verify.js'

export default {
  fetch(request, env) {
    const { pathname } = new URL(request.url)
    if (pathname === '/__bench/empty') return new Response(null, { status: 204 })
    if (pathname === '/') {
      return new Response('hello from isère\n', { headers: { 'Content-Type': 'text/plain' } })
    }
    if (pathname === '/verify') return verify.fetch(request, env)
    return new Response('not found\n', { status: 404 })
  },
}
