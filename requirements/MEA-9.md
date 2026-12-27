# MEA-9 — A branch of the lv_obj removal is measured against one stored baseline of its integration head

## need

Every lane of the lv_obj removal built its base on both chips and ran the callgrind band twice itself, often
half its work, and two figures went wrong that way: a band reported as 0 because the second base run failed,
and a flash rise of +1,060 B instead of +512 B because a hand-written compile line left out the branch's own
define. One baseline per integration head, measured once by one tool that reads each tree's flags from that
tree's own build, removes both the repeated work and both kinds of error.

## accepts

- `python3 tools/lvbase.py make SHA` on a clean worktree at SHA stores STORE/SHA12/ with a manifest naming the tool version, the host toolchains and minutes per stage
- it stores lumilang.c.obj text, data and bss and the linked image's sections for esp32c3-4mb and esp32s3-4mb, the lumilang.c compile flags read from each chip's own compile_commands.json
- it stores the band: EMPTY, every sixth corpus document and three controls, build, draw, patch and settle callgrind Ir [host, 480x480], run twice; every other document once
- it stores the compared screens' Ir and RAM after build [wasm32], every document's RAM after build [wasm32, 480x480], and every document's picture hash and dump rows at 480x480 and 320x240
- `make` stores nothing and exits 1 when a build or a row failed or the two band runs disagree on a row's outcome; `python3 tools/test_lvbase.py` shows each refusal
- `python3 tools/lvbase.py compare SHA TREE` builds only TREE, with its own flags, and prints flash per chip against the 256 B gate and any flag the head adds or drops
- it prints every band row slower than base and whether it is inside the row's band, the screens, RAM after build, and every document whose picture or dump differs; `--only` keeps it to named documents
- `compare` refuses a baseline with no manifest, another tool version or a missing part
- the manifest names the host build's tree path and a hash of each file its compiles read outside the tree, and `compare` refuses a head built at a path of another length or with any such file differing, naming it
