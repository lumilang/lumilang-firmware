# CAP-7 — Each shipped image's flash and internal RAM are held to a baseline that only rises with a named reason

## need

Pull requests each added one to five kilobytes of flash and tens to hundreds of bytes of
internal RAM, and nothing held the total: PLG-14 refuses only an image that no longer fits
its slot and PLG-73 only one under 48 KiB of free DRAM, so every step below those walls
passed unseen until a 4 MB class was within two signing steps of its slot. A growth is
fine when it buys something; it has to be named, against the requirement it serves, in
the change that makes it, and a saving has to stay saved.

## accepts

- every image CI builds (esp32s3, esp32p4 and each 4 MB class) is measured from its own link map, in the panel job, with no build of its own: code, read-only data, static internal DRAM and IRAM (`tools/imagebudget.py check`)
- an emulator build (PANEL_SIM=1) has no figures: `measure` refuses it, since its S3 image leaves out the sleep and Wi-Fi code a board runs (`tools/imagebudget.py selftest`)
- `measure` says when a build has broker settings in it, as a lab's login shell adds them, and prints none of them (`tools/imagebudget.py selftest`)
- a figure above `benchmarks/image-budget.json` by more than its noise (none; read-only data 1 KiB) fails, naming it, as does a baselined figure no longer measured and an image within 64 KiB of its slot; one below it by more only warns, with the `record` line, so a saving never fails a pull request (CI-40)
- a baseline raised in a pull request fails unless its reason is new, names a register id or says `unknown`, and carries the raise, main commit and date `record` writes; past the figure's tolerance (code 256 B, read-only data 1 KiB, RAM 32 B) the PR body also has a `Budget:` line naming the figure, its growth and that id
- `tools/imagebudget.py record` writes a raise or a saving in one line, and the check prints that line with the figures filled in
- the figures and their deltas are in the panel job's step summary on every run
- `tools/imagebudget.py lower` writes only the savings into the baseline and never a raise, for the scheduled run to record (CI-40)
- `tools/imagebudget.py selftest` breaks each rule and is refused, before every check, and shows that a saving warns, that growth next to a saving still fails and that a saving never excuses growth
- internal heap free at boot is held per class on QEMU, against the figure in `benchmarks/image-budget.yml`
- (report-only, no gate) the size report comment shows each native library the Android APK ships, per ABI, `.text`, `.rodata` and file, main -> head, and main publishes them (`tools/android_sizes.py selftest`, `tools/sizereport.py selftest`)
- (warning, no gate) the comment warns for each library and ABI whose `.text` plus `.rodata` grew more than 256 B against main; 256 B or a shrink does not warn (`tools/sizereport.py selftest`)

## note

2026-11-05: an image's slot is the one its table has (targets.json `app_slot_bytes`); the P4's is 6,291,456 (OTA-1), so its image budget is 6,225,920 and no baseline figure moved.

2026-10-22: added after display-fleet#2972 grew the esp32s3 image 3-4.5 KB with nothing
to hold it. Status gap: the boot-heap line is measured once on QEMU, not checked by CI,
since the panel job boots nothing; the check is display-fleet#3087.

2026-11-20: a LumiLang or LVGL code raise is held by CI-53's ceiling from the first byte, not by the 256 B line above.

2026-12-08: the Android app's libraries joined the size report after display-fleet#5260 read 0 B on the six chips (`LUMILANG_PX(1)` is 1 there) and moved the density-2 libraries uncounted; a growth threshold for them is the owner's.
