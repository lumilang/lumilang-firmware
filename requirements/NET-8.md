# NET-8 — An own-subnet ARP sweep lists the panel's live neighbours, bounded and visible, and can be aimed nowhere else

## need

Finding the devices on the panel's own network (display-fleet#3325) takes the one probe that asks: an ARP
request for each address of the panel's own subnet, then a connect to eight fixed ports of each host that
answered. It is the only new reach of that issue, since every `tcp` plugin can already connect anywhere, so it
is held to what the owner of the panel can see and stop. No target or port can be named. The subnet is the
interface's own, a /24 at widest. A sweep is bounded in hosts, time, rate and count, ends by itself and says
why, shows on the console strip while it runs, and gives each host's address and MAC to its caller only, never
to a log. Only an armed dev Python session under a per-run grant may call it; the capability stays apart from
`network`, which sends nothing.

## accepts

- the call takes no target and no port, every address asked is in the interface's own subnet, and a port check goes to a host that answered ARP, from a fixed list of eight (host test over a mock network, with a mutant for each gate)
- a subnet wider than /24, no usable address, no ARP, a sweep running, one within 5 minutes of the last, and a seventh in a boot are each refused by name before a packet is sent
- a sweep ends by itself within 60 s as done, deadline, stopped or link-lost, counts the addresses not asked and the hosts not port-checked, and counts answers past 64 in `dropped` instead of losing them
- the console strip shows the subnet and progress while it runs and the result after; one log line at begin, end and refusal carries the subnet, counts and run id, and no MAC address is in any log line
- a port check connects and closes, and reads and writes zero bytes
- the dev Python session reaches it only under PYRUN `neighbours=own` (test_cap_python_dev.py)
- on esp32c3 in QEMU against SLIRP it finds exactly 10.0.2.2 and 10.0.2.3, finds an open port on a bridged service, ends by its deadline, and makes every lwIP call in the TCP/IP task
- plugc's REACH for `neighbours` is `lan`, and `network` stays `none`

## note

2026-10-29. Step B of the design in display-fleet#3325; step A (asking by mDNS and SSDP) is separate work and
no part of this. The grant is the Python host's, as `ble=` is for a connection: the core refuses everything
else, and no store set carries the capability until the SEC-3 grant exists.
