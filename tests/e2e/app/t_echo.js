// Echoes the request as JSON, so tests can check what reached the handler; ?as=bytes
// echoes the body as it came (arrayBuffer), ?as=json parses it, ?as=length reads it as text
// and answers only its length (so a body at the budget needs one copy of the JS heap, not three).
export default {
  async fetch(request) {
    const url = new URL(request.url)
    const as = url.searchParams.get('as')
    if (as === 'bytes') return new Response(await request.arrayBuffer(), { headers: { 'content-type': 'application/octet-stream' } })
    if (as === 'json') return Response.json({ parsed: await request.json() })
    if (as === 'length') return Response.json({ length: (await request.text()).length })
    const headers = {}
    request.headers.forEach((v, k) => { headers[k] = v })
    return Response.json({
      method: request.method,
      path: url.pathname,
      query: url.search,
      headers,
      body: await request.text(),
    })
  },
}
