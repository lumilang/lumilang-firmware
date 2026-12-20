#!/usr/bin/env python3
"""The broker manifests keep every listener that shipped images dial (display-fleet#213). @req DEV-12 @req OTA-20

    python3 tools/brokercheck.py check      every mqtt(s)://host:<nodePort> in build.yml reaches a listener of its scheme,
                                            and only the owner's accounts may write disp/<id>/dn/confirm (OTA-20)
    python3 tools/brokercheck.py selftest   check fails with the 1883 listener, its Service port or TLS removed
    python3 tools/brokercheck.py live       read-only, run before any apply: the cluster against k8s/mosquitto/
"""
import copy
import json
import re
import subprocess
import sys
from pathlib import Path

import yaml

ROOT = Path(__file__).resolve().parent.parent
CONFIGMAP = ROOT / "k8s/mosquitto/configmap.yml"
DEPLOYMENT = ROOT / "k8s/mosquitto/deployment.yml"
WORKFLOW = ROOT / ".github/workflows/build.yml"
NODE_PORTS = range(30000, 32768)


def listeners(configuration):
    """{port: carries TLS} for each `listener` block of a mosquitto.conf."""
    found, port = {}, None
    for line in configuration.splitlines():
        words = line.split()
        if words[:1] == ["listener"]:
            port = int(words[1])
            found[port] = False
        elif port is not None and words[:1] == ["certfile"]:
            found[port] = True
    return found


def service_ports(service):
    """{nodePort: port} of the mosquitto Service."""
    return {entry["nodePort"]: entry["port"] for entry in service["spec"]["ports"] if "nodePort" in entry}


def dialed(workflow):
    """{(scheme, nodePort)} that build.yml compiles into images."""
    return {(scheme, int(port)) for scheme, port in re.findall(r"\b(mqtts?)://[\w.-]+:(\d+)", workflow) if int(port) in NODE_PORTS}


def problems(configuration, service, workflow):
    found, published, wanted = listeners(configuration), service_ports(service), dialed(workflow)
    if not wanted:
        return ["build.yml names no mqtt(s)://host:<nodePort>; the check reads nothing"]
    out = []
    for scheme, node_port in sorted(wanted):
        port = published.get(node_port)
        if port is None:
            out.append(f"{scheme}://...:{node_port}: the Service publishes no nodePort {node_port}")
        elif port not in found:
            out.append(f"{scheme}://...:{node_port}: Service port {port} has no `listener {port}`")
        elif found[port] != (scheme == "mqtts"):
            out.append(f"{scheme}://...:{node_port}: `listener {port}` {'has' if found[port] else 'lacks'} TLS")
    return out


def topic_matches(rule, topic):
    """Whether an ACL topic filter (+ and #) covers a concrete topic."""
    wanted, levels = rule.split("/"), topic.split("/")
    for index, level in enumerate(wanted):
        if level == "#":
            return True
        if index >= len(levels) or level not in ("+", levels[index]):
            return False
    return len(wanted) == len(levels)


def writers(rules, topic):
    """The users the acl lets publish `topic`; a `pattern` rule is every user's, so it counts as `*` (@req OTA-20)."""
    found, user = set(), None
    for line in rules.splitlines():
        words = line.split()
        if words[:1] == ["user"]:
            user = words[1]
        elif words[:2] in (["topic", "write"], ["topic", "readwrite"]) and user and topic_matches(words[2], topic):
            found.add(user)
        elif words[:1] == ["topic"] and len(words) == 2 and user and topic_matches(words[1], topic):
            found.add(user)   # a bare `topic X` is read and write
        elif words[:2] in (["pattern", "write"], ["pattern", "readwrite"]) and topic_matches(words[2].replace("%u", "+"), topic):
            found.add("*")
    return found


def confirm_problems(rules):
    """dn/confirm confirms an image on probation, so only the owner's accounts write it: never the dev MCP, a lab or a device."""
    allowed = writers(rules, "disp/ident/dn/confirm")   # mqttid: ok a stand-in id: the rule is matched against the topic filter, no panel is named
    out = [f"{user} may write disp/<id>/dn/confirm, which confirms an image" for user in sorted(allowed) if user in ("lumilang-mcp", "*") or user.startswith("lab-")]
    return out if "server" in allowed else out + ["no account but a device may write disp/<id>/dn/confirm: the owner's `server` cannot"]


def manifests():
    """{kind: document} of deployment.yml."""
    return {document["kind"]: document for document in yaml.safe_load_all(DEPLOYMENT.read_text()) if document}


def repository():
    configuration = yaml.safe_load(CONFIGMAP.read_text())["data"]["mosquitto.conf"]
    return configuration, manifests()["Service"], WORKFLOW.read_text()


def access_rules():
    return yaml.safe_load(CONFIGMAP.read_text())["data"]["acl"]


def check():
    found = problems(*repository()) + confirm_problems(access_rules())
    for line in found:
        print(f"brokercheck: {line}")
    print(f"brokercheck: {'FAIL' if found else 'ok'}")
    return 1 if found else 0


def selftest():
    configuration, service, workflow = repository()
    without_port = copy.deepcopy(service)
    without_port["spec"]["ports"] = [entry for entry in service["spec"]["ports"] if entry["port"] != 1883]
    mutants = {
        "listener 1883 removed": (re.sub(r"(?m)^listener 1883$", "", configuration), service, workflow),
        "Service port 1883 removed": (configuration, without_port, workflow),
    }
    if any(scheme == "mqtts" for scheme, _ in dialed(workflow)):
        mutants["TLS removed from 8883"] = (re.sub(r"(?m)^certfile .*$", "", configuration), service, workflow)
    else:   # nothing dials TLS here, so a plain listener dialed as mqtts:// stands in for the TLS mismatch
        mutants["a plain listener dialed as mqtts://"] = (configuration, service, workflow.replace("mqtt://", "mqtts://"))
    quiet = [name for name, mutant in mutants.items() if not problems(*mutant)]
    rules = access_rules()
    rule_mutants = {
        "lumilang-mcp may write dn/#": rules.replace("topic write disp/+/dn/ctrl", "topic write disp/+/dn/#"),
        "a lab account may write dn/#": rules + "\nuser lab-x\ntopic write disp/+/dn/#\n",
        "every device may write dn/#": rules + "\npattern write disp/%u/dn/#\n",
        "the server may not": rules.replace("topic write disp/+/dn/#", "topic write disp/+/dn/ctrl", 1),
    }
    quiet += [name for name, mutant in rule_mutants.items() if not confirm_problems(mutant)]
    mutants = {**mutants, **rule_mutants}
    for name in quiet:
        print(f"brokercheck selftest: no finding when {name}")
    print(f"brokercheck selftest: {'FAIL' if quiet else 'ok'} ({len(mutants)} mutants)")
    return 1 if quiet else 0


def kubectl(kind, name):
    return json.loads(subprocess.run(["kubectl", "-n", "dev-cluster", "get", kind, name, "-o", "json"],
                                     check=True, capture_output=True, text=True).stdout)


def blocks(text):
    """{(head, line)} of directives; mosquitto comments are whole lines, and `#` is also a topic wildcard."""
    head, found = "", set()
    for raw in text.splitlines():
        line = " ".join(raw.split())
        if line.startswith(("listener ", "user ")):
            head = line
        if line and not line.startswith("#"):
            found.add((head, line))
    return found


def service_shape(service):
    return service["spec"].get("type", "ClusterIP"), sorted((entry["port"], entry.get("nodePort")) for entry in service["spec"]["ports"])


def deployment_shape(deployment):
    pod = deployment["spec"]["template"]["spec"]
    ports = sorted((entry["containerPort"], entry.get("hostPort")) for entry in pod["containers"][0].get("ports", []))
    return ports, sorted(volume["hostPath"]["path"] for volume in pod["volumes"] if "hostPath" in volume)


def live():
    """ConfigMap directives, Service ports, container ports and hostPaths; never reads a Secret."""
    repository_map = yaml.safe_load(CONFIGMAP.read_text())["data"]
    repository_kinds = manifests()
    live_map, live_service = kubectl("configmap", "mosquitto-config")["data"], kubectl("service", "mosquitto")
    live_deployment = kubectl("deployment", "mosquitto")
    drift = []
    for key in sorted(set(repository_map) | set(live_map)):
        repository_lines, live_lines = blocks(repository_map.get(key, "")), blocks(live_map.get(key, ""))
        drift += [f"{key}: only in repo [{head}] {line}" for head, line in sorted(repository_lines - live_lines)]
        drift += [f"{key}: only live [{head}] {line}" for head, line in sorted(live_lines - repository_lines)]
    for kind, shape, cluster in (("Service", service_shape, live_service), ("Deployment", deployment_shape, live_deployment)):
        if shape(repository_kinds[kind]) != shape(cluster):
            drift.append(f"{kind}: repo {shape(repository_kinds[kind])}, live {shape(cluster)}")
    for line in drift:
        print(f"brokercheck live: {line}")
    print(f"brokercheck live: {'DRIFT' if drift else 'in step'}")
    return 1 if drift else 0


if __name__ == "__main__":
    commands = {"check": check, "selftest": selftest, "live": live}
    if sys.argv[1:] in (["-h"], ["--help"]):
        print(__doc__)
        sys.exit(0)
    if len(sys.argv) != 2 or sys.argv[1] not in commands:
        sys.exit(__doc__)
    sys.exit(commands[sys.argv[1]]())
