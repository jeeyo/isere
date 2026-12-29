// Every request that isn't a file in this directory comes here. env is "env" in ../isere.json.
/** @type {ExportedHandler<typeof import('../isere.json').env>} */
export default {
  async fetch(request, env) {
    const { pathname } = new URL(request.url)
    if (pathname !== '/') {
      return new Response('not found\n', { status: 404 })
    }
    return new Response(`${env.greeting} from isère\n`, {
      headers: { 'content-type': 'text/plain' },
    })
  },
}
