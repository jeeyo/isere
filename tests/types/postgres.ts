// Compiled, never run: types/postgres.d.ts.
import postgres from 'isere:postgres'

interface User { id: number; name: string }

export async function use(url: string) {
  const sql: postgres.Sql = postgres(url, {
    ssl: 'verify-ca', idle_timeout: 60, max_rows: 10, park: false,
    types: { bigint: postgres.BigInt }, transform: { undefined: null },
  })
  postgres({ host: 'localhost', port: 5432, max: 1 })

  const [row] = await sql`select now() as now`
  row.now.getTime()
  const users = await sql<User[]>`select id, name from users where id = ${1}`
  const name: string = users[0].name
  const command: string = users.command
  // @ts-expect-error null when the statement doesn't count rows
  users.count.toFixed()
  // @ts-expect-error
  users[0].email

  const user: User = { id: 1, name }
  await sql`insert into users ${sql(user, 'name')}`
  await sql`insert into users ${sql([user, user])}`
  await sql`select ${sql(['id', 'name'])} from ${sql('users')} where id in ${sql([1, 2])}`
  await sql`insert into t values (${sql.json({ a: 1 })}, ${sql.array(['a'], 1009)}, ${sql.typed.bigint(1n)})`
  // @ts-expect-error not a column
  sql(user, 'email')
  // @ts-expect-error not a query
  await sql('users').execute()

  const rows: any[][] = await sql`select 1`.values()
  await sql.unsafe('select $1::int', [1], { simple: false })
  await sql.unsafe('select 1; select 2').simple()

  const n: number = await sql.begin('read only', async (sql) => {
    await sql.savepoint(async (sql) => { await sql`select 1` })
    // @ts-expect-error the transaction ends the connection's use, not sql.end()
    sql.end
    return 1
  })
  const [[a], second] = await sql.begin((sql) => [sql<User[]>`select 1`, sql`select 2`])
  const id: number = a.id
  await sql.end()

  try {
    await sql`select 1/0`
  } catch (e) {
    if (e instanceof postgres.PostgresError) console.log(e.code, e.constraint_name)
  }
  // @ts-expect-error not in isère's client
  sql.listen
  return [rows, command, n, id, second.count]
}
