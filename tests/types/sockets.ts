// Compiled, never run: types/sockets.d.ts.
import { connect, park, unpark, type Socket } from 'isere:sockets'

export async function use() {
  const plain: Socket = connect({ hostname: 'db.example.com', port: 5432 }, { secureTransport: 'starttls' })
  const { remoteAddress } = await plain.opened
  const socket = plain.startTls({ expectedServerHostname: 'db.example.com' })
  const writer = socket.writable.getWriter()
  await writer.write('hello')
  await writer.write(new Uint8Array(4))
  const reader = socket.readable.getReader()
  const { value, done } = await reader.read()
  // @ts-expect-error undefined once done
  value.length
  if (!done) console.log(value.length, remoteAddress)
  reader.releaseLock()
  writer.releaseLock()
  park(socket, 'db', { idleMs: 60000 })
  const again: Socket | null = unpark('db')
  if (again) await again.close()
  connect('db.example.com:5432')
  // @ts-expect-error
  connect('db.example.com:5432', { secureTransport: 'tls' })
  // @ts-expect-error only getReader()
  socket.readable.pipeTo(null)
}
