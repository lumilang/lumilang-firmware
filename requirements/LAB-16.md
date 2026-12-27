# LAB-16 — A control-channel verb name has exactly one handler

## need

The control channel is one namespace with two halves. `panel/main/ctrl_channel.c` answers a fixed set of core verbs, and a composed plugin adds its own through `cap_control_register()` (PLG-13). A line must reach the one handler that owns its verb. When two answer to one name the loser is unreachable while both are composed, silently, because the line is answered.

Liveness and network reachability are two such verbs and different questions. "Is this board up" is a bare echo the core answers with no plugin composed (`ALIVE`, answered `@@HERE`); "can it open a connection to that host" is a plugin's probe (`PING <ip>`). One name cannot carry both.

Half the namespace is enforced. `cap_control_register()` refuses a prefix another plugin claimed and names the clash. The core's verbs are not in that registry and match first, as a prefix, so one can take a line a plugin registered for, unreported.

## accepts

- a bare liveness echo and a network probe are separate verbs: `ALIVE` is answered `@@HERE` by a core carrying no plugins, and `PING <ip>` reaches the plugin that registered it
- two plugins claiming one prefix is refused at registration and named, rather than resolved by link order
- the core's verbs are listed where a plugin author reads them (`panel/CONTROL.md`), so the names a plugin may not claim are readable without reading `ctrl_channel.c`
- a core verb matches a whole verb and not a prefix of a longer one, so a line the core does not own reaches `cap_control_dispatch()` - **not met**: `handle_line()` matches with `strncmp` against a fixed length, so any longer line beginning with a core verb's letters is taken by the core
- a plugin registering a name the core already answers is refused the way a second plugin's clash is - **not met**: the core's verbs are outside the registry, so the clash is invisible to it and the plugin is shadowed silently

## note

The two unmet lines are one mechanism: the core's verbs are not registered in
the table `cap_control_register()` guards, so neither the whole-verb match nor
the clash report can see them. Putting them in that table answers both.

Until it is, the core's verb list in `panel/CONTROL.md` is what a plugin
author has to check a new prefix against by hand.

