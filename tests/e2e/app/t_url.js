// new URL(?u=..., ?base=...), every property as JSON, or the error's name.
export default {
  fetch(request) {
    const q = new URL(request.url).searchParams
    try {
      const u = q.get('base') !== null ? new URL(q.get('u'), q.get('base')) : new URL(q.get('u'))
      const before = u.searchParams.get('a')
      u.search = '?a=changed'
      return Response.json({
        protocol: u.protocol, host: u.host, hostname: u.hostname, port: u.port, pathname: u.pathname,
        search: u.search, hash: u.hash, origin: u.origin, href: u.href, string: String(u), json: JSON.stringify(u),
        before, after: u.searchParams.get('a'),
      })
    } catch (e) {
      return Response.json({ error: e.name })
    }
  },
}
