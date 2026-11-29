// The app's one handler. isère serves .well-known/jwks.json from this directory itself;
// every other request comes here.
import * as verify from './verify.js'

export default {
  async fetch(request, env, ctx) {
    const { pathname } = new URL(request.url)
    if (pathname === '/verify') {
      if (request.method !== 'GET' && request.method !== 'HEAD') {
        return new Response('method not allowed\n', { status: 405, headers: { allow: 'GET, HEAD' } })
      }
      return verify.default.fetch(request, env, ctx)
    }
    return new Response('not found\n', { status: 404 })
  },
}
