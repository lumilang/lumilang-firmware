/* @req PLG-58 */
#include "whole_body.h"

#include <limits.h>

esp_err_t whole_body_read(const whole_body_source_t *source, char *buffer, size_t capacity, size_t *received)
{
    *received = 0;
    if (capacity == 0) {
        return ESP_ERR_INVALID_SIZE;
    }
    size_t filled = 0;
    char past;
    int got = 0;
    for (;;) {
        size_t room = capacity - 1 - filled;
        /* A full buffer still asks for one byte: with no length declared, only that byte says the body went on. */
        got = room ? source->read(source->client, buffer + filled, room > INT_MAX ? INT_MAX : (int) room)
                   : source->read(source->client, &past, 1);
        if (got <= 0) {
            break;
        }
        filled += (size_t) got;
        if (!room) {
            *received = filled;
            buffer[0] = '\0';
            return ESP_ERR_INVALID_SIZE;
        }
    }
    *received = filled;
    if (got < 0 || !source->complete(source->client)) {
        buffer[0] = '\0';
        return ESP_FAIL;
    }
    buffer[filled] = '\0';
    return ESP_OK;
}
