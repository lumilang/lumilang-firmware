#!/usr/bin/env python3
"""The broker manifests keep every listener that shipped images dial (display-fleet#213). @req DEV-12

    python3 tools/brokercheck.py check      every mqtt(s)://host:<nodePort> in build.yml reaches a listener of its scheme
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


def manifests():
    """{kind: document} of deployment.yml."""
    return {document["kind"]: document for document in yaml.safe_load_all(DEPLOYMENT.read_text()) if document}


def repository():
    configuration = yaml.safe_load(CONFIGMAP.read_text())["data"]["mosquitto.conf"]
    return configuration, manifests()["Service"], WORKFLOW.read_text()


def check():
    found = problems(*repository())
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
        "TLS removed from 8883": (re.sub(r"(?m)^certfile .*$", "", configuration), service, workflow),
    }
    quiet = [name for name, mutant in mutants.items() if not problems(*mutant)]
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
