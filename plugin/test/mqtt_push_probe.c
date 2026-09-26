/*
 * A module pushed over MQTT for issue #472's round-trip evidence, not one
 * composed into any image. Exactly the plug_* ABI wasm_host.c hosts
 * (plug_init/view/event/stop/tick - calculator-wasm/calc.c's own five
 * exports), with no imports at all: it never calls plug_refresh or
 * plug_home, so it needs neither of the two host functions wasm_host.c
 * publishes. A constant document, returned the same packed-i64 way calc.c
 * does - offset in the high half, length in the low - so the host can find
 * it without either side holding the other's pointer past one call.
 *
 * Built by plugin/test/test_qemu.py's "mqttplug" case with the same wasi-sdk
 * clang invocation plugin/plugins/calculator-wasm/CMakeLists.txt uses,
 * rather than through that CMakeLists itself: the bytes under test are
 * exactly the ones nothing in the booted image was built to carry.
 */
static const char DOC[] =
    "{\"lumilang\":1,\"id\":\"pushed_probe\",\"root\":{\"type\":\"col\",\"width\":\"fill\","
    "\"height\":\"fill\",\"justify\":\"center\",\"align\":\"center\",\"children\":["
    "{\"type\":\"label\",\"id\":\"pushed_472\",\"text\":\"PUSHED 472 OK\",\"class\":\"big\"}"
    "]},\"classes\":{\"big\":{\"font\":\"title\",\"color\":\"muted\"}}}";

__attribute__((export_name("plug_init")))
int plug_init(void) { return 0; }

__attribute__((export_name("plug_view")))
unsigned long long plug_view(void)
{
    unsigned int off = (unsigned int) (unsigned long) DOC;
    unsigned int len = (unsigned int) (sizeof(DOC) - 1);
    return ((unsigned long long) off << 32) | (unsigned long long) len;
}

__attribute__((export_name("plug_event")))
void plug_event(void) { }

__attribute__((export_name("plug_stop")))
void plug_stop(void) { }

__attribute__((export_name("plug_tick")))
void plug_tick(void) { }
