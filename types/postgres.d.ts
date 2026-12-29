// isère's Postgres client (lib/postgres.js), with the names the npm package `postgres` has
// for the same types. AGENTS.md lists what differs from it.

declare module 'isere:postgres' {
  /** Make it in the handler, and `await sql.end()` before responding. */
  function postgres(url: string | URL | null | undefined, options?: postgres.Options): postgres.Sql
  function postgres(options?: postgres.Options): postgres.Sql

  namespace postgres {
    /** An error the server reported. The connection stays usable. */
    class PostgresError extends Error {
      private constructor()
      readonly name: 'PostgresError'
      /** The SQLSTATE, such as `23505`. */
      readonly code: string
      readonly severity: string
      readonly severity_local: string
      readonly detail?: string
      readonly hint?: string
      readonly position?: string
      readonly where?: string
      readonly schema_name?: string
      readonly table_name?: string
      readonly column_name?: string
      readonly data_type_name?: string
      readonly constraint_name?: string
      /** The statement that failed. */
      readonly query?: string
    }

    /** `{ types: { bigint: postgres.BigInt } }` makes `int8` a `BigInt` instead of a string. */
    const BigInt: PostgresType<bigint>

    interface PostgresType<T = any> {
      /** The type OID values are sent as. */
      to: number
      /** The type OIDs `parse` is for. */
      from: number | number[]
      parse?(text: string): T
      serialize?(value: T): unknown
    }

    interface Options {
      host?: string
      port?: number
      database?: string
      username?: string
      password?: string
      /**
       * On and verified unless the host is `localhost` or `127.0.0.1`. `true`, `require` and
       * `verify-full` check the certificate and its name, `verify-ca` only who signed it.
       */
      ssl?: boolean | 'disable' | 'require' | 'verify-ca' | 'verify-full'
      /** Startup parameters, such as `application_name`. */
      connection?: Record<string, string | number | boolean>
      types?: Record<string, PostgresType>
      transform?: { undefined?: unknown }
      /** Seconds the connection stays parked after `sql.end()`: 300 unless given, 0 for no limit. */
      idle_timeout?: number | null
      /** isère's own: `false` closes the connection at `sql.end()` instead of parking it. */
      park?: boolean
      /** isère's own: a result over this rejects with `RESULT_TOO_LARGE`. 1000 unless given. */
      max_rows?: number
      /** isère's own: a result over this rejects with `RESULT_TOO_LARGE`. 16 KB unless given. */
      max_result_bytes?: number
      /** Ignored: isère has one connection per `sql`. */
      max?: number
      /** Ignored. */
      prepare?: boolean
    }

    type Row = Record<string, any>

    interface Column {
      name: string
      /** The type's OID. */
      type: number
    }

    /** The rows, with what the statement did. */
    type RowList<T extends readonly any[] = Row[]> = T & {
      /** `null` for a statement that doesn't count rows. */
      count: number | null
      command: string
      columns: Column[]
    }

    /** A query that runs once it is awaited, or a fragment inside another one. */
    interface PendingQuery<T extends readonly any[] = Row[]> extends Promise<RowList<T>> {
      /** Runs it without waiting for it. */
      execute(): this
      /** Uses the simple protocol, which takes no parameters. */
      simple(): this
      /** Gives each row as an array of its values. */
      values(): PendingQuery<any[][]>
    }

    /** A value sent as a given type. */
    interface Parameter<T = any> {
      readonly value: T
      readonly type: number
    }

    /** What `sql(...)` returns: only for use inside `` sql`...` ``. */
    interface Helper {
      readonly first: unknown
      readonly rest: unknown[]
    }

    interface Typed {
      <T>(value: T, type: number): Parameter<T>
      /** The types named in the `types` option. */
      [name: string]: (value: any, type?: any) => Parameter
    }

    /** What `sql` and a transaction's `sql` share. */
    interface ISql {
      /** Values are sent as parameters; other queries and helpers become part of the text. */
      <T extends readonly any[] = Row[]>(template: TemplateStringsArray, ...values: any[]): PendingQuery<T>
      /** Identifiers: `sql('users')`, `sql('id', 'name')`. */
      (name: string, ...names: string[]): Helper
      /** Identifiers, or a list of values after `in`. */
      (list: readonly (string | number | bigint | boolean | Date | null)[]): Helper
      /** An object's columns, or several objects', for `insert`, `update`, `values` and `select`. */
      <T extends object>(rows: T | readonly T[], ...columns: (keyof T & string)[]): Helper
      <T extends object>(rows: T | readonly T[], columns: readonly (keyof T & string)[]): Helper

      /** Runs a string. Without values it may hold several statements, and then gives an array of results. */
      unsafe<T extends readonly any[] = any[]>(text: string, values?: any[], options?: { simple?: boolean }): PendingQuery<T>
      unsafe<T extends readonly any[] = any[]>(text: string, options: { simple?: boolean }): PendingQuery<T>
      /** A `jsonb` value; a plain array parameter is a Postgres array. */
      json(value: unknown): Parameter
      /** An array, with the OID of its array type. */
      array<T extends readonly any[]>(value: T, type?: number): Parameter<T>
      typed: Typed
      types: Typed
    }

    /** What a transaction's function gives: queries in an array are waited for. */
    type Result<T> = T extends readonly any[] ? { -readonly [K in keyof T]: Awaited<T[K]> } : Awaited<T>

    interface TransactionSql extends ISql {
      /** Undoes only its own statements when `fn` throws. */
      savepoint<const T>(fn: (sql: TransactionSql) => T): Promise<Result<T>>
      savepoint<const T>(name: string, fn: (sql: TransactionSql) => T): Promise<Result<T>>
    }

    interface Sql extends ISql {
      /**
       * Commits when `fn` resolves and rolls back when it throws. Inside, use only the `sql`
       * that `fn` gets. `fn` may return an array of queries. `mode` is, for example, `read only`.
       */
      begin<const T>(fn: (sql: TransactionSql) => T): Promise<Result<T>>
      begin<const T>(mode: string, fn: (sql: TransactionSql) => T): Promise<Result<T>>
      /** Waits for the queries asked for, then parks the connection for the next request. */
      end(): Promise<void>
    }
  }

  export default postgres
}
