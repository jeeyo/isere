# An isère app that talks to Postgres: isère's lib/pg.js laid under app/.
#
#   cmake -B build                                   # Linux, QuickJS
#   ISERE_CONFIG='{"DATABASE_URL":"postgres://user:pw@host/db"}' ./build/isere_postgres
#
# A board has no CA bundle: -DPOSTGRES_CA_FILE=<pem> embeds the certificates that sign the
# server's (a self-hosted CA, or e.g. ISRG Root X1 for a hosted Postgres) for sslmode=verify-*.
cmake_minimum_required(VERSION 3.19)

# isère, from the isere/ submodule (or ISERE_PATH), and the board's toolchain
include(isere/cmake/isere_import.cmake)

project(isere_postgres C CXX ASM)

isere_init()
set(POSTGRES_CA_FILE "" CACHE FILEPATH "PEM certificates to embed for TLS (optional)")
set(ca)
if(POSTGRES_CA_FILE)
  set(ca CA_FILE ${POSTGRES_CA_FILE})
endif()
# isère's lib/ first, so the app's own files win: './pg.js' comes from there
isere_add_app(isere_postgres APP_DIRS ${ISERE_PATH}/lib app ${ca})
