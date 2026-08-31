/*
 * A Samsung TV remote, which cannot currently be built, on purpose.
 *
 * Samsung's remote API is a websocket, and nothing in plugin/caps/ publishes a
 * `websocket` capability. So this plugin exists as a manifest that asks for one
 * and a source file that would use it, and any set containing it is refused by
 * plugin/plugc.py with the capability named — before a compiler is invoked,
 * before an image exists, and therefore long before a panel on a wall could
 * discover the problem for itself.
 *
 * That is the argument for resolving dependencies at build time in one line.
 * The file does not compile because cap_websocket.h is not in the tree; it is
 * never handed to a compiler because resolution fails first.
 */
#include "cap_websocket.h"
#include "plug.h"

static esp_err_t init(void)
{
    return cap_ws_open("ws://192.168.1.10:8001/api/v2/channels/samsung.remote.control");
}

const plug_api_t samsung_tv_api = {
    .init = init,
};
