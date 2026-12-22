import argparse
import csv
import itertools
import json
import os
import platform
import shutil
import subprocess
import sys
from concurrent.futures import ThreadPoolExecutor, as_completed
from pathlib import Path

PHASES = ("offline", "okvs_aggregation", "label_membership", "last_party_test", "reconstruction")


def write_json(path, data):
    temporary = path.with_suffix(".tmp")
    temporary.write_text(json.dumps(data, indent=2) + "\n", encoding="utf-8")
    temporary.replace(path)


def run_case(case, binary, threads, destination, base_port=None, timeout=None):
    parties, exponent, query, trial = case
    stem = f"m{parties:02d}-p{exponent:02d}-{query}-r{trial:02d}"
    cmd = [binary, str(parties), str(exponent), query, str(threads)]
    if base_port is not None:
        cmd += ["tcp", str(base_port)]
    try:
        completed = subprocess.run(cmd, text=True, capture_output=True, check=False, timeout=timeout)
    except subprocess.TimeoutExpired as exc:
        detail = exc.stderr or b""
        if isinstance(detail, bytes):
            detail = detail.decode("utf-8", errors="replace")
        (destination / (stem + ".log")).write_text(f"Timed out after {timeout}s.\n" + detail,
                                                  encoding="utf-8")
        raise RuntimeError(f"{stem} timed out after {timeout}s") from exc
    (destination / (stem + ".log")).write_text(completed.stderr, encoding="utf-8")
    if completed.returncode != 0:
        raise RuntimeError(f"{stem} exited {completed.returncode}")
    row = json.loads(completed.stdout)
    expected = (parties, exponent, query, threads)
    if tuple(row.get(k) for k in ("parties", "exponent", "query", "threads")) != expected:
        raise ValueError(f"{stem} produced case metadata that disagrees with its command")
    if row.get("verified") is not True or row.get("matches") != (1 << exponent) // 8:
        raise ValueError(f"{stem} failed the synthetic oracle")
    if set(row["phases"]) != set(PHASES):
        raise ValueError(f"{stem} did not report the expected phases")
    expected_transport = "tcp-loopback" if base_port is not None else "coproto-in-process"
    if row.get("transport", "coproto-in-process") != expected_transport:
        raise ValueError(f"{stem} used the wrong transport")
    if base_port is not None and (
        row.get("connection_count") != 2 * parties - 4 or row.get("connection_wall_seconds", 0) <= 0
    ):
        raise ValueError(f"{stem} did not establish the expected TCP connections")
    row["trial"] = trial
    row["elements_per_party"] = 1 << exponent
    row["total"] = {
        metric: sum(row["phases"][phase][metric] for phase in PHASES)
        for metric in ("wall_seconds", "cpu_seconds", "tx_bytes")
    }
    row["online"] = {
        metric: sum(row["phases"][phase][metric] for phase in PHASES if phase != "offline")
        for metric in row["total"]
    }
    write_json(destination / (stem + ".json"), row)
    return stem, row


def main():
    p = argparse.ArgumentParser(description="Run independent sample alignment benchmark cases")
    p.add_argument("--parties", nargs="+", default=[3, 5, 10], type=int)
    p.add_argument("--exponents", nargs="+", default=[16, 17, 18, 19, 20], type=int)
    p.add_argument("--queries", nargs="+", default=["intersection", "difference"],
                   choices=["intersection", "difference"])
    p.add_argument("--repeats", type=int, default=1)
    p.add_argument("--jobs", type=int, default=1, help="concurrent independent benchmark processes")
    p.add_argument("--threads", type=int, default=1, help="native workers per primitive invocation")
    p.add_argument("--backend", default="align-native")
    p.add_argument("--image-id", default=os.environ.get("ALIGN_IMAGE_ID", "unrecorded"))
    p.add_argument("--output", type=Path, required=True, help="new directory for this run")
    p.add_argument("--tcp-port-base", type=int, help="base of nonoverlapping per-case loopback TCP port ranges")
    p.add_argument("--timeout", type=int, default=900, help="maximum seconds per case")
    p.add_argument("--network-metadata", type=Path, help="recorded network profile and calibration JSON")
    a = p.parse_args()
    if min(a.repeats, a.jobs, a.threads, a.timeout) < 1:
        p.error("--repeats, --jobs, --threads and --timeout must be positive")
    if any(m < 3 or m > 10 for m in a.parties) or any(k < 4 or k > 20 for k in a.exponents):
        p.error("supported bounds are 3..10 parties and 4..20 for the exponent")
    if any(len(values) != len(set(values)) for values in (a.parties, a.exponents, a.queries)):
        p.error("duplicate cases would overwrite results")
    binary = shutil.which(a.backend)
    if not binary:
        p.error("native executable unavailable. Build the experiment Docker target first.")
    cases = list(itertools.product(a.parties, a.exponents, a.queries, range(1, a.repeats + 1)))
    if a.tcp_port_base is not None and (
        a.tcp_port_base < 1024 or a.tcp_port_base + 32 * len(cases) > 65535
    ):
        p.error("TCP port plan does not fit the available port range")
    if a.network_metadata and a.tcp_port_base is None:
        p.error("network metadata requires TCP transport")
    network = json.loads(a.network_metadata.read_text(encoding="utf-8")) if a.network_metadata else None
    a.output.mkdir(parents=True, exist_ok=False)
    write_json(a.output / "manifest.json", {
        "platform": platform.platform(), "machine": platform.machine(),
        "cpu_visible": os.cpu_count(), "backend": binary, "image_id": a.image_id,
        "jobs": a.jobs, "threads": a.threads, "case_count": len(cases),
        "parties": a.parties, "exponents": a.exponents, "queries": a.queries,
        "repeats": a.repeats, "timeout_seconds": a.timeout,
        "transport": "coproto-in-process" if a.tcp_port_base is None else "tcp-loopback",
        "network": network,
    })
    failures = {}
    results = {}
    with ThreadPoolExecutor(max_workers=a.jobs) as executor:
        futures = {}
        for i, case in enumerate(cases):
            base_port = None if a.tcp_port_base is None else a.tcp_port_base + 32 * i
            futures[executor.submit(run_case, case, binary, a.threads, a.output,
                                    base_port, a.timeout)] = case
        for task in as_completed(futures):
            case = futures[task]
            try:
                name, row = task.result()
                results[name] = row
                print(name, "verified", flush=True)
            except (OSError, RuntimeError, ValueError, KeyError) as exc:
                failures[str(case)] = str(exc)
                print(case, "failed:", exc, file=sys.stderr, flush=True)
    write_json(a.output / "summary.json", {
        "expected": len(cases), "verified": len(results),
        "failures": failures, "results": dict(sorted(results.items())),
    })
    columns = ["parties", "exponent", "elements_per_party", "query", "trial", "threads",
               "matches", "phase", "wall_seconds", "cpu_seconds", "tx_bytes"]
    with (a.output / "metrics.csv").open("w", newline="", encoding="utf-8") as file:
        sheet = csv.DictWriter(file, fieldnames=columns)
        sheet.writeheader()
        for _, row in sorted(results.items()):
            static = {name: row[name] for name in columns[:7]}
            for phase, values in (*row["phases"].items(), ("online", row["online"]), ("total", row["total"])):
                sheet.writerow(dict(static, phase=phase, **values))
    return int(bool(failures))


if __name__ == "__main__":
    sys.exit(main())
