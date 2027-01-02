# isère's own firmware: an app like any other, built with isère's CMake API (cmake/isere.cmake).
# An app project of your own does the same; see examples/hello-world.
cmake_minimum_required(VERSION 3.19)

set(ISERE_PATH "${CMAKE_CURRENT_LIST_DIR}")
include(cmake/isere_import.cmake)

project(isere C CXX ASM)

# the application: one or more app directories (index.js handles every request, other files
# are served as they are); by default the JWT example (examples/jwks), and the test scripts
# lay tests/e2e/app over it
set(ISERE_APP_DIRS "${CMAKE_CURRENT_SOURCE_DIR}/examples/jwks/app" CACHE STRING "App directories to embed (;-separated)")

set(ISERE_APP_CA_FILE "" CACHE FILEPATH "CA bundle embedded in the isère example firmware")

isere_init()
# the jwks example's isere.json: name, version and env
isere_add_app(isere APP_DIRS ${ISERE_APP_DIRS} MANIFEST examples/jwks/isere.json CA_FILE "${ISERE_APP_CA_FILE}")
