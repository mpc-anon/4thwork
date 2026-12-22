"""Run one native process per party and measure synchronized phase completion."""
import argparse
import csv
from contextlib import ExitStack
import itertools
import json
import os
from pathlib import Path
import secrets
import selectors
import subprocess
import time

from bench.run import write_json

PHASES = ("offline", "online")
QUERIES = ("intersection", "difference")


def collect(processes, deadline):
    lines = {}
    pending = {process.stdout.fileno(): bytearray() for process in processes}
    with selectors.DefaultSelector() as selector:
        for party, process in enumerate(processes, start=1):
            selector.register(process.stdout, selectors.EVENT_READ, party)
        while len(lines) < len(processes):
            remaining = deadline - time.monotonic()
            if remaining <= 0:
                raise TimeoutError(f"waiting for parties {sorted(set(range(1, len(processes) + 1)) - lines.keys())}")
            for key, _ in selector.select(remaining):
                data = os.read(key.fd, 65536)
                if not data:
                    process = processes[key.data - 1]
                    try:
                        status = process.wait(timeout=.25)
                    except subprocess.TimeoutExpired:
                        status = process.poll()
                    raise RuntimeError(f"party {key.data} closed its output (exit status {status})")
                pending[key.fd].extend(data)
                if b"\n" in pending[key.fd]:
                    line, rest = pending[key.fd].split(b"\n", 1)
                    if rest:
                        raise RuntimeError(f"unexpected extra record from party {key.data}")
                    lines[key.data] = line.decode("utf-8")
                    selector.unregister(key.fileobj)
    return [lines[party] for party in range(1, len(processes) + 1)]


def run_case(destination, parties, exponent, query, threads, base, timeout, beaver=False,
             network_phase=None, prepared=False):
    case = f"m{parties:02d}-p{exponent:02d}-{query}"
    processes = []
    deadline = time.monotonic() + timeout
    mode = "prepared" if prepared else "beaver" if beaver else "shared"
    public_seed = [str(secrets.randbits(64)) for _ in range(2)]
    if network_phase:
        network_phase("offline")
    with ExitStack() as logs:
        try:
            for role in range(1, parties + 1):
                command = ["align-native", "party", *map(str, (parties, exponent, query, threads, role, base)),
                           *public_seed]
                if mode != "shared":
                    command.append(mode)
                errors = logs.enter_context((destination / f"{case}-party{role:02d}.log").open("wb"))
                processes.append(subprocess.Popen(command, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                                  stderr=errors))
            for ready in ("ready", "offline-ready"):
                try:
                    if collect(processes, deadline) != [ready] * parties:
                        raise RuntimeError("inconsistent phase markers")
                except RuntimeError as error:
                    raise RuntimeError(f"{case} during {ready}: {error}") from error
                if network_phase and ready == "offline-ready":
                    network_phase("online")
                # Linux CLOCK_MONOTONIC is shared across the party processes.
                start = f"{time.monotonic_ns() + 50_000_000}\n".encode()
                for process in processes:
                    process.stdin.write(start)
                    process.stdin.flush()
            try:
                roles = [json.loads(line) for line in collect(processes, deadline)]
            except RuntimeError as error:
                raise RuntimeError(f"{case} during online execution: {error}") from error
            for role, process in enumerate(processes, start=1):
                if process.wait(timeout=max(0, deadline - time.monotonic())):
                    raise RuntimeError(f"{case} party {role} failed")
        finally:
            for process in processes:
                if process.poll() is None:
                    process.kill()
                process.wait()
                process.stdin.close()
                process.stdout.close()
    expected = (1 << exponent) // 8
    if roles[0].get("verified") is not True or roles[0].get("matches") != expected:
        raise ValueError(f"{case} failed the correctness oracle")
    for i, role in enumerate(roles):
        if role["party"] != i + 1:
            raise ValueError(f"{case} returned the wrong party identity")
        if role.get("reconstruction", "shared") != mode:
            raise ValueError(f"{case} did not run the requested reconstruction mode")
        if beaver:
            triple = role.get("triple_preprocessing")
            if role["party"] in (1, 2, parties):
                correction_bytes = 2 * 128 * 16 * (1 << exponent)
                if (triple is None or triple["wall_seconds"] <= 0 or
                    not correction_bytes <= triple["tx_bytes"] <= sum(role["offline"]["sent_to"])):
                    raise ValueError(f"{case} reported inconsistent offline triple costs for party {i + 1}")
            elif triple is not None:
                raise ValueError(f"{case} incorrectly charged triple generation to helper {i + 1}")
        for phase in PHASES:
            counts = role[phase]["sent_to"]
            if len(counts) != parties or counts[i] or any(count < 0 for count in counts):
                raise ValueError(f"{case} returned invalid traffic for party {i + 1}")
            role[phase]["tx_bytes"] = sum(counts)
            role[phase]["rx_bytes"] = sum(peer[phase]["sent_to"][i] for peer in roles)
    aggregates = {}
    for phase in PHASES:
        measurements = [r[phase] for r in roles]
        aggregates[phase] = {
            "last_party_wall_seconds": max(r["wall_seconds"] for r in measurements),
            "p1_wall_seconds": measurements[0]["wall_seconds"],
            "cpu_seconds": sum(r["cpu_seconds"] for r in measurements),
            "max_party_cpu_seconds": max(r["cpu_seconds"] for r in measurements),
            "tx_bytes": sum(r["tx_bytes"] for r in measurements),
        }
    record = {"parties": parties, "exponent": exponent, "query": query, "threads": threads,
              "matches": expected, "transport": "tcp-per-party-process", "roles": roles,
              "reconstruction": mode,
              "aggregates": aggregates}
    write_json(destination / f"{case}.json", record)
    print(f"{case} verified | P1 online {aggregates['online']['p1_wall_seconds']:.3f} s", flush=True)
    return record


def write_csv(destination, results):
    fixed = ("parties", "exponent", "query", "threads", "matches")
    for name, columns in (
        ("party-metrics", (*fixed, "party", "phase", "wall_seconds", "cpu_seconds", "tx_bytes", "rx_bytes")),
        ("case-metrics", (*fixed, "phase", "last_party_wall_seconds", "p1_wall_seconds",
                          "cpu_seconds", "max_party_cpu_seconds", "tx_bytes")),
    ):
        with (destination / f"{name}.csv").open("w", encoding="utf-8", newline="") as file:
            writer = csv.DictWriter(file, fieldnames=columns)
            writer.writeheader()
            for record in results:
                static = {key: record[key] for key in fixed}
                if name == "party-metrics":
                    for role in record["roles"]:
                        for phase in PHASES:
                            costs = {key: value for key, value in role[phase].items() if key != "sent_to"}
                            writer.writerow(dict(static, party=role["party"], phase=phase, **costs))
                else:
                    for phase, costs in record["aggregates"].items():
                        writer.writerow(dict(static, phase=phase, **costs))

    with (destination / "match-breakdown.csv").open("w", encoding="utf-8", newline="") as file:
        fields = (*fixed, "party", "step", "wall_seconds", "tx_bytes")
        writer = csv.DictWriter(file, fieldnames=fields)
        writer.writeheader()
        for record in results:
            static = {key: record[key] for key in fixed}
            for role in record["roles"]:
                for step, costs in role.get("profile", {}).get("absence_breakdown", {}).items():
                    writer.writerow(dict(static, party=role["party"], step=step, **costs))


def cpu_environment():
    limits = {"visible_cpus": os.cpu_count(), "cpu_affinity_count": len(os.sched_getaffinity(0))}
    for key, filename in (("cgroup_cpu_limit", "cpu.max"), ("cgroup_memory_limit", "memory.max")):
        path = Path("/sys/fs/cgroup") / filename
        if path.is_file():
            limits[key] = path.read_text(encoding="utf-8").strip()
    return limits


def run_matrix(destination, smoke, network, profile_match=False,
               beaver=False, full_scale=False, network_phase=None, prepared=False):
    if smoke:
        cases = [(3, 8, "intersection"), (3, 8, "difference"),
                 (5, 8, "intersection"), (10, 8, "difference")]
    elif beaver and not full_scale:
        cases = list(itertools.product((3, 5, 10), (10, 12), QUERIES))
    elif profile_match:
        cases = list(itertools.product((3, 10), (16, 20), ("difference",)))
    else:
        cases = list(itertools.product((3, 5, 10), range(16, 21), QUERIES))
    destination.mkdir()
    write_json(destination / "manifest.json", {
        "network": network, "transport": "tcp-per-party-process", "cases": cases,
        "image_id": os.environ.get("ALIGN_IMAGE_ID", "unrecorded"),
        "cpu_environment": cpu_environment(), "threads_per_primitive": 1, "match_profile": profile_match,
        "reconstruction": "prepared" if prepared else "beaver" if beaver else "shared",
    })
    results = []
    failures = {}
    for i, (parties, exponent, query) in enumerate(cases):
        try:
            results.append(run_case(destination, parties, exponent, query, 1, 30000 + i * 32,
                                    timeout=180 if smoke else 3600 if beaver else 900,
                                    beaver=beaver,
                                    network_phase=network_phase, prepared=prepared))
        except (OSError, ValueError, RuntimeError, subprocess.TimeoutExpired) as exc:
            failures[f"{parties}/{exponent}/{query}"] = str(exc)
            print(f"Party-process case failed: {exc}", flush=True)
            break
    write_csv(destination, results)
    write_json(destination / "summary.json", {
        "expected": len(cases), "verified": len(results), "failures": failures,
    })
    return int(bool(failures))


def run_worker_screen(destination, network):
    destination.mkdir()
    combinations = list(itertools.product((1, 2, 4), QUERIES))
    write_json(destination / "manifest.json", {
        "network": network, "parties": 10, "exponent": 20,
        "workers_per_primitive": [1, 2, 4], "cpu_environment": cpu_environment(),
        "image_id": os.environ.get("ALIGN_IMAGE_ID", "unrecorded"),
    })
    results = []
    failures = {}
    for i, (workers, query) in enumerate(combinations):
        folder = destination / f"workers-{workers}"
        folder.mkdir(exist_ok=True)
        try:
            results.append(run_case(folder, 10, 20, query, workers, 30000 + i * 32, 900))
        except (OSError, ValueError, RuntimeError, subprocess.TimeoutExpired) as exc:
            failures[f"{workers}/{query}"] = str(exc)
            print(f"Worker setting {workers}, {query}: {exc}", flush=True)
    write_csv(destination, results)
    write_json(destination / "summary.json", {
        "expected": len(combinations), "verified": len(results), "failures": failures,
    })
    return int(bool(failures))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output", required=True, type=Path)
    parser.add_argument("--smoke", action="store_true")
    args = parser.parse_args()
    raise SystemExit(run_matrix(args.output, args.smoke, None))
