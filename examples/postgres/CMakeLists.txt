# An isère app that talks to Postgres: isère's lib/pg.js laid under app/.
#
#   cmake -B build                                   # Linux, QuickJS
#   ISERE_CONFIG='{"DATABASE_URL":"postgres://user:pw@host/db"}' ./build/isere_postgres
cmake_minimum_required(VERSION 3.19)

# finds isère (ISERE_PATH, ./isere, or GitHub) and sets up the board's toolchain
include(isere_import.cmake)

project(isere_postgres C CXX ASM)

isere_init()
# isère's lib/ first, so the app's own files win: './pg.js' comes from there
isere_add_app(isere_postgres APP_DIRS ${ISERE_PATH}/lib app)
