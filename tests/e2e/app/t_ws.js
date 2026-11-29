// WebSocket endpoint for tests/e2e/websocket.test.mjs. The first message decides nothing:
// each message is a command or is echoed back.
//   ?mode=greet   sends "hello" before the 101 has gone out
//   ?mode=closes  answers with the close events this module has seen (JSON), as plain HTTP
//   ?mode=plain   answers an upgrade request with a plain 200
//   ?mode=close   closes straight away, before the 101 has gone out
// Commands: "close" (server closes with 4000 "bye"), "spin" (runs away), "throw" (the
// listener throws), "count" (open sockets, from module state), "big:N" (an N-byte reply),
// "oom" (allocates until the engine runs out of heap).
const closes = []
let open = 0

export default {
  fetch(request) {
    const mode = new URL(request.url).searchParams.get('mode') || 'echo'
    if (mode === 'closes') return Response.json(closes)
    if (mode === 'plain') return new Response('not a socket\n')

    const [client, server] = Object.values(new WebSocketPair())
    server.accept()
    open++
    if (mode === 'greet') server.send('hello')
    if (mode === 'close') server.close(4001, 'not today')

    server.addEventListener('message', (event) => {
      const data = event.data
      if (data === 'close') return server.close(4000, 'bye')
      if (data === 'spin') for (;;) {}
      if (data === 'throw') throw new Error('listener failed on purpose')
      if (data === 'oom') {
        const keep = []
        for (;;) keep.push(new Array(1024).fill(keep.length))
      }
      if (data === 'count') return server.send(String(open))
      if (typeof data === 'string' && data.startsWith('big:')) return server.send('x'.repeat(Number(data.slice(4))))
      server.send(data)
    })
    // a second listener: still called when the first throws
    server.addEventListener('message', (event) => {
      if (event.data === 'throw') server.send('still here')
    })
    server.addEventListener('close', (event) => {
      open--
      closes.push({ code: event.code, reason: event.reason, wasClean: event.wasClean })
    })
    return new Response(null, { status: 101, webSocket: client, headers: { 'x-socket': 'yes' } })
  },
}
