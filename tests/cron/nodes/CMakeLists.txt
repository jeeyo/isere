# Three nodes that share crons: the app tests/cron/nodes/nodes.test.mjs runs (tools/raft.sh crons).
# The addresses are of no device: the tests give theirs with ISERE_NODES.
cmake_minimum_required(VERSION 3.19)
include(${CMAKE_CURRENT_LIST_DIR}/../../../cmake/isere_import.cmake)
project(isere_cron_nodes C CXX ASM)
isere_init()
isere_add_app(isere_cron_nodes APP_DIRS app)
