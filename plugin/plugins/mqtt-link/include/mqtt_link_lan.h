#pragma once
/* @req PROV-2. One blocking browse (JOIN_BROWSE_MS) on a worker: the servers that answered, at most JOIN_SERVERS_MAX. */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "mqtt_link_join.h"

size_t lan_browse(join_server_t *rows);

/* Any task: a browse under way ends with what it has. */
void lan_browse_stop(void);

/* One answer to the question `query_id`, sent from `address`, as a row; false for anything else, a skipped record
 * logged. The packet's TXT is rewritten in place. */
bool lan_answer_take(uint8_t *packet, size_t length, uint16_t query_id, const char *address, join_server_t *row);
