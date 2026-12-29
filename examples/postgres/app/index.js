import postgres from 'isere:postgres'
import { api } from './api.js'

// JSON can't carry bytes or dates: { "$bytes": "<hex>" } and { "$date": "<iso>" } stand for them
function revive(v) {
  if (v && typeof v === 'object' && typeof v.$bytes === 'string') return Uint8Array.fromHex(v.$bytes)
  if (v && typeof v === 'object' && typeof v.$date === 'string') return new Date(v.$date)
  return v
}

function plain(v) {
  if (v instanceof Uint8Array) return { $bytes: v.toHex() }
  if (typeof v === 'bigint') return { $bigint: String(v) }
  if (v instanceof Date) return { $date: v.toISOString() }
  return v
}

function result(rows) {
  return {
    command: rows.command,
    count: rows.count,
    columns: rows.columns.map((c) => c.name),
    rows: rows.map((row) => Object.fromEntries(Object.entries(row).map(([k, v]) => [k, plain(v)]))),
  }
}

function failure(e) {
  return { error: e.name, message: e.message, code: e.code }
}

// POST /query { statements: [{ text, values }], options (postgres()'s; bigint: true for postgres.BigInt), transaction, fail }: each statement
// in turn on one connection (inside a transaction if asked, thrown out of it if fail)
async function query(request, env) {
  const body = await request.json()
  const options = body.options || {}
  if (options.bigint) options.types = { bigint: postgres.BigInt }
  const sql = postgres(body.url || env.DATABASE_URL, options)
  const out = []
  const each = async (q) => {
    for (const s of body.statements) {
      try {
        out.push(result(await q.unsafe(s.text, (s.values || []).map(revive), { simple: false })))
      } catch (e) {
        out.push(failure(e))
        if (body.transaction) throw e
      }
    }
    if (body.fail) throw new Error('deliberate failure')
  }
  /** @type {string | ReturnType<typeof failure>} */
  let outcome = 'ok'
  try {
    if (body.transaction) await sql.begin(each)
    else await each(sql)
  } catch (e) {
    outcome = failure(e)
  }
  await sql.end()
  return Response.json({ outcome, results: out })
}

/** @type {ExportedHandler<typeof import('../isere.json').env>} */
export default {
  async fetch(request, env) {
    const { pathname } = new URL(request.url)
    if (pathname === '/query' && request.method === 'POST') return query(request, env)
    if (pathname === '/api') {
      const sql = postgres(env.DATABASE_URL)
      try {
        return Response.json(await api(sql))
      } finally {
        await sql.end()
      }
    }
    if (pathname === '/') {
      const sql = postgres(env.DATABASE_URL)
      try {
        const [row] = await sql`select now() as now, version() as version`
        return Response.json(row)
      } finally {
        await sql.end()
      }
    }
    return new Response('not found\n', { status: 404 })
  },
}
