# Rung 2, second use: who calls cJSON_GetObjectItem.
#
# A breakpoint whose `commands` end in `continue` never stops the program, so
# the run is still a run - and `bt 2` at every hit prints the callee and its
# immediate caller. Piped through sort|uniq -c that is a caller histogram for
# one render, which is the flattest call graph gdb can produce and the thing
# rung 1's flat table cannot answer: -finstrument-functions gives the call
# site's address to the tracer, but a tracer that recorded call sites would be
# recording them for all 6,257 calls a render makes, and this asks only about
# the one function under suspicion.
set pagination off
set confirm off
set backtrace past-main off
break cJSON_GetObjectItem
commands 1
  silent
  bt 2
  continue
end
run
