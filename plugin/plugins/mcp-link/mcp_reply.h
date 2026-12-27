#pragma once
/* A control verb's answer, gathered off the tasks that print it. @req SEC-29 */
#include <stdbool.h>
#include <stddef.h>

typedef struct {
    char *text;   /* the caller's to free; NULL with a reason */
    bool cut;     /* the room ran out */
} mcp_answer_t;

/* Feeds `line` as an agent's and waits for its answer, some seconds at most. NULL, or why there is none. One thread at a time. */
const char *mcp_reply_run(const char *line, size_t room, mcp_answer_t *answer);
