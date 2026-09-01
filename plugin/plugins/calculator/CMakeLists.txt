# The keypad is data, not code: the same LumiLang document lumilang/lumilangcheck.py
# validates in CI, embedded rather than pasted into a C string where nothing
# would ever check it.
idf_component_register(
    SRCS "calculator.c"
    REQUIRES plug
    EMBED_TXTFILES "calculator.lumi.json"
)
