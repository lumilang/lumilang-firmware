# Rung 2: gdb as an exact call counter.
#
# `ignore <bp> <huge>` tells gdb to keep counting hits and never stop at them,
# and `info breakpoints` then prints "breakpoint already hit N times". That is
# an exact count of calls to a function, on an unmodified binary, with no
# recompilation and nothing linked in - which is the thing this rung has that
# rung 1 does not. It is also two orders of magnitude slower, because every
# hit is a trap into the debugger, so it is run over a handful of renders and
# not thousands.
#
#   gdb -q -batch -x count.gdb --args ./bench_lumilang.attr \
#       --quiet --input clock --dir in --warmup 0 --iters 4
set pagination off
set confirm off
break cJSON_GetObjectItem
break case_insensitive_strcmp
break P
break bound
break truthy
break size_of
break apply_styles
break build
break lumilang_render
break parse_doc
ignore 1 100000000
ignore 2 100000000
ignore 3 100000000
ignore 4 100000000
ignore 5 100000000
ignore 6 100000000
ignore 7 100000000
ignore 8 100000000
ignore 9 100000000
ignore 10 100000000
run
info breakpoints
