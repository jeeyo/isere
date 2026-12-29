// The rest of the client's API, one of each, in a transaction that is rolled back.
async function api(sql) {
  const out = {}
  const undo = new Error('undo')
  await sql.begin(async (sql) => {
    await sql`create temporary table people (id int, name text, tags text[], extra jsonb, born date)`

    // rows from objects: all their keys, or the columns named
    const people = [
      { id: 1, name: 'Ada', tags: ['a "quoted" one', 'b,c'], extra: sql.json([1, { two: 2 }]), born: new Date(0) },
      { id: 2, name: 'Bob', tags: [], extra: null, born: null },
      { id: 3, name: 'Cid', tags: ['x', null], extra: { x: 1 }, born: '1999-12-31' },
    ]
    out.inserted = (await sql`insert into people ${sql(people)}`).count
    await sql`update people set ${sql({ name: 'Bea', id: 9 }, 'name')} where id = ${2}`
    out.rows = await sql`select * from people order by id`

    // identifiers, lists, and fragments put together from conditions
    const byName = (name) => sql`and name = ${name}`
    out.fragment = await sql`
      select ${sql(['id', 'name'])} from ${sql('pg_temp.people')}
      where id in ${sql([1, 2])} ${byName('Bea')} order by ${sql('id')}`
    out.any = (await sql`select id from people where id = any(${[1, 3]}) order by id`).map((r) => r.id)
    out.values = await sql`select id, name from people order by id limit 2`.values()

    // a savepoint undoes its own statements only
    await sql.savepoint(async (sql) => {
      await sql`delete from people`
      await sql`select 1/0`
    }).catch((e) => { out.savepoint = e.code })
    out.afterSavepoint = (await sql`select count(*)::int as n from people`)[0].n

    // the simple protocol: several statements, several results
    out.several = (await sql.unsafe('select 1 as a; select 2 as b')).map((rows) => rows[0])
    throw undo
  }).catch((e) => { if (e !== undo) throw e })

  // queries returned as an array run in order, in one transaction
  const [[a], [b]] = await sql.begin((sql) => [sql`select 1 as x`, sql`select ${2}::int as x`])
  out.array = [a.x, b.x]

  const failed = (p) => Promise.resolve(p).then(() => 'no error', (e) => e.code)
  out.undefinedValue = await failed(sql`select ${undefined}`)
  out.notTagged = sql('people').then
    ? await (async () => { await sql('people') })().catch((e) => e.code)
    : 'no then'
  // a failed statement undoes the transaction even when it is caught
  out.caught = await failed(sql.begin(async (sql) => { await sql`select 1/0`.catch(() => {}) }))
  out.never = 0
  sql`select ${{ toJSON() { out.never++ } }}::jsonb`          // never awaited, so never run
  return out
}

export { api }      // JerryScript has no `export async function`
