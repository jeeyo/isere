#ifndef ISERE_CRON_NODES_H_
#define ISERE_CRON_NODES_H_

#ifdef __cplusplus
extern "C" {
#endif

#include <stddef.h>
#include <stdint.h>

#include "logger.h"

// Crons shared by the devices "nodes" in isere.json lists (ISERE_WITH_NODES): they elect one of
// them with Raft, it starts the runs, and all of them store which runs have ended. While a
// majority is up, each run happens at least once; it can happen again when a node fails or is
// cut off before it could tell the others that a run ended.
//
// A new leader can't know whether its predecessor had started a run that is due, so it starts
// that one only once the predecessor's would have ended.

#define ISERE_NODES_MAX 7

// "<ip>:<port>,...", and the key they share; each app has its own (cmake/nodes.c.in)
extern const char isere_nodes[];
extern const char isere_nodes_key[];

// Takes part as soon as the clock is set and the device has one of the addresses. What goes
// wrong is logged; the server works without it.
void isere_cron_nodes_start(isere_logger_t *logger);
void isere_cron_nodes_stop(void);
// a run of the app's cron i has ended (src/cron.c)
void isere_cron_nodes_ended(uint32_t i, uint64_t scheduled_ms, int status);
// this node's view of the others as a JSON object, for /__metrics; returns its length
int isere_cron_nodes_json(char *buf, size_t size);

#ifdef __cplusplus
}
#endif

#endif /* ISERE_CRON_NODES_H_ */
