# isère and Postgres

An isère app that talks to Postgres with isère's client, which has the API of [postgres.js](https://github.com/porsager/postgres): the wire protocol in JS ([`lib/postgres.js`](../../lib/postgres.js)), SCRAM-SHA-256 logins, TLS, and values that always travel as parameters.

```js
import postgres from 'isere:postgres'

const sql = postgres(env.DATABASE_URL)
const users = await sql`select id, name from users where id = ${id}`
await sql.end()
```

Importing `'isere:postgres'` is what puts the client in the firmware; `CMakeLists.txt` needs nothing for it.

```sh
cmake -B build && cmake --build build -j
ISERE_CONFIG='{"DATABASE_URL":"postgres://user:password@127.0.0.1:5432/db"}' ./build/isere_postgres &
curl http://127.0.0.1:8080/
```

- `GET /` answers the server's time and version.
- `GET /api` runs one of each of the client's features ([`app/api.js`](app/api.js)).
- `POST /query` runs the statements in its JSON body; it is what `tests/postgres` drives.

[`AGENTS.md`](../../AGENTS.md#postgres) lists what the client has and how it differs from postgres.js.
