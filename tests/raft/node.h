#ifndef ISERE_TESTS_RAFT_NODE_H_
#define ISERE_TESTS_RAFT_NODE_H_

#include <stddef.h>

#include "logger.h"
#include "request.h"

// Raft inside an isère process, for tests/raft/cluster.test.mjs; built with -DISERE_RAFT_TEST=ON
// only. What the cluster agrees on is a list of strings. Configured by the environment (see
// node.c) and used at /__raft:
//
//   /__raft                 this node's state, as JSON
//   /__raft?log             the agreed strings, one per line
//   /__raft?propose=<text>  asks to add one; answers {"id": n}, or 409 when it isn't the leader
//   /__raft?result=<n>      what became of it: {"result": "pending"}, "ok", or an error

int raft_test_node_start(isere_logger_t *logger);
void raft_test_node_stop(void);
void raft_test_node_handle(isere_request_t *req, const char *query, size_t len);

#endif /* ISERE_TESTS_RAFT_NODE_H_ */
