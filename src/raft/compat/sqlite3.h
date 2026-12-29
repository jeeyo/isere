#ifndef ISERE_RAFT_COMPAT_SQLITE3_H_
#define ISERE_RAFT_COMPAT_SQLITE3_H_

// Stands in for SQLite's header: dqlite's tracing includes its public dqlite.h, which
// names these types. dqlite's sources also rely on it for <stdarg.h>.

#include <stdarg.h>

typedef struct sqlite3 sqlite3;
typedef struct sqlite3_vfs sqlite3_vfs;
typedef long long sqlite3_int64;
typedef unsigned long long sqlite3_uint64;

#endif /* ISERE_RAFT_COMPAT_SQLITE3_H_ */
