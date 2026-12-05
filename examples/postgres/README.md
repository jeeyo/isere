# isère and Postgres

An isère app that talks to Postgres with isère's [`lib/pg.js`](../../lib/pg.js): the wire
protocol in JS over `connect()` from `isere:sockets`, SCRAM-SHA-256 logins, and values that
always travel as parameters.

```js
import { connect } from 'isere:sockets'
import { postgres } from './pg.js'

const sql = postgres(env.DATABASE_URL, { connect })
const users = await sql`select id, name from users where id = ${id}`
await sql.end()
```

`CMakeLists.txt` lays isère's `lib/` under `app/`: `isere_add_app(... APP_DIRS ${ISERE_PATH}/lib app)`.

```sh
cmake -B build && cmake --build build -j
ISERE_CONFIG='{"DATABASE_URL":"postgres://user:password@127.0.0.1:5432/db"}' ./build/isere_postgres &
curl http://127.0.0.1:8080/
```

`GET /` answers the server's time and version. `POST /query` runs the statements in its JSON
body; it is what `tests/postgres` drives.
