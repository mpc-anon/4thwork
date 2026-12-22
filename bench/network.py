"""Configure one isolated Docker loopback network profile, then run the native matrix."""

import argparse
from concurrent.futures import ThreadPoolExecutor
import json
import os
from pathlib import Path
import re
import socket
import subprocess
import sys
import time

PROFILES = {"lan": (100, 1000), "wan": (40_000, 200)}
PAYLOAD = bytes(64 * 1024)
TRANSFER_BLOCKS = 128


def command(*args, timeout=20):
    try:
        return subprocess.check_output(args, text=True, stderr=subprocess.STDOUT, timeout=timeout)
    except subprocess.CalledProcessError as error:
        raise RuntimeError(f"{' '.join(args)} failed\n{error.output}") from error


def calibrate_tcp():
    """Time one actual 8 MiB TCP stream and its application acknowledgement."""
    with socket.socket() as listener:
        listener.settimeout(30)
        listener.bind(("127.0.0.1", 0))
        listener.listen(1)

        def receive():
            conn, _ = listener.accept()
            with conn:
                conn.settimeout(30)
                total = 0
                while True:
                    part = conn.recv(len(PAYLOAD))
                    if not part:
                        break
                    total += len(part)
                conn.sendall(total.to_bytes(8, "big"))

        with ThreadPoolExecutor(max_workers=1) as pool:
            receiver = pool.submit(receive)
            with socket.create_connection(listener.getsockname(), timeout=30) as client:
                start = time.perf_counter()
                for _ in range(TRANSFER_BLOCKS):
                    client.sendall(PAYLOAD)
                client.shutdown(socket.SHUT_WR)
                with client.makefile("rb") as stream:
                    received = int.from_bytes(stream.read(8), "big")
                elapsed = time.perf_counter() - start
            receiver.result()
    expected = TRANSFER_BLOCKS * len(PAYLOAD)
    if received != expected:
        raise RuntimeError("TCP calibration transferred the wrong byte count")
    return {"bytes": received, "seconds": elapsed, "goodput_mbit_s": received * 8 / elapsed / 1e6}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("profile", choices=PROFILES)
    parser.add_argument("--output", required=True, type=Path, help="new case output subdirectory")
    parser.add_argument("--smoke", action="store_true", help="three small correct-output cases only")
    parser.add_argument("--distributed", action="store_true", help="one native process per party")
    parser.add_argument("--tune", action="store_true", help="screen native worker counts")
    parser.add_argument("--profile-match", action="store_true", help="profile four asymmetric difference cases")
    parser.add_argument("--beaver", action="store_true", help="use OT-preprocessed Beaver reconstruction")
    parser.add_argument("--full-scale", action="store_true", help="run the full Beaver experiment matrix")
    parser.add_argument("--online-only", action="store_true", help="shape online traffic only")
    parser.add_argument("--prepared-gather", action="store_true", help="preprocess both private gathers offline")
    args = parser.parse_args()
    if args.tune and (not args.distributed or args.smoke):
        parser.error("--tune requires --distributed and a full run")
    if args.profile_match and (not args.distributed or args.smoke or args.tune):
        parser.error("--profile-match requires --distributed and no other run mode")
    if args.beaver and (not args.distributed or args.tune or args.profile_match):
        parser.error("--beaver requires --distributed and no other comparison mode")
    if args.full_scale and not args.beaver:
        parser.error("--full-scale requires --beaver")
    if args.online_only and not args.beaver:
        parser.error("--online-only requires --beaver")
    if args.prepared_gather and not args.beaver:
        parser.error("--prepared-gather requires --beaver")
    if os.environ.get("ALIGN_ISOLATED_NETWORK") != "1":
        parser.error("run from the documented --network none container")
    # In addition to the launcher flag, check the namespace before changing any queue.
    links = json.loads(command("ip", "-j", "link", "show"))
    if [item["ifname"] for item in links] != ["lo"]:
        parser.error("network namespace must contain only its loopback interface")
    if args.output.exists():
        parser.error("the result directory already exists")
    args.output.parent.mkdir(parents=True, exist_ok=True)
    delay, rate = PROFILES[args.profile]
    shape = ("tc", "qdisc", "replace", "dev", "lo", "root", "netem",
             "delay", f"{delay}us", "rate", f"{rate}mbit", "limit", "50000")
    command(*shape)
    shaped = True

    def network_phase(phase):
        nonlocal shaped
        if phase == "offline" and shaped:
            command("tc", "qdisc", "del", "dev", "lo", "root")
            shaped = False
        elif phase == "online" and not shaped:
            command(*shape)
            shaped = True
    evidence_path = args.output.parent / (args.output.name + "-network.json")
    ping = command("ping", "-c", "5", "-i", "0.2", "127.0.0.1")
    stats = re.search(r"= ([\d.]+)/([\d.]+)/([\d.]+)/[\d.]+ ms", ping)
    if not stats:
        raise RuntimeError("could not parse the measured loopback RTT")
    evidence = {
        "profile": args.profile, "interface": "lo", "qdisc": "netem",
        "shaping_scope": "online_only" if args.online_only else "offline_and_online",
        "configured_one_way_delay_us": delay, "nominal_rtt_ms": delay * 2 / 1000,
        "configured_shared_rate_mbit_s": rate, "queue_limit_packets": 50_000,
        "ping_rtt_ms": dict(zip(("min", "mean", "max"), map(float, stats.groups()), strict=True)),
        "tcp_calibration": calibrate_tcp(),
        "qdisc_before": json.loads(command("tc", "-j", "-s", "qdisc", "show", "dev", "lo")),
    }
    evidence_path.write_text(json.dumps(evidence, indent=2) + "\n", encoding="utf-8")
    print(json.dumps(evidence, indent=2), flush=True)
    if args.distributed:
        from bench.distributed import run_matrix, run_worker_screen
        if args.tune:
            code = run_worker_screen(args.output, evidence)
        else:
            code = run_matrix(args.output, args.smoke, evidence, profile_match=args.profile_match,
                              beaver=args.beaver, full_scale=args.full_scale,
                              network_phase=network_phase if args.online_only else None,
                              prepared=args.prepared_gather)
    elif args.smoke:
        checks = [(3, 8, "intersection"), (3, 8, "difference"), (10, 8, "difference")]
        args.output.mkdir()
        for i, (parties, exponent, query) in enumerate(checks):
            out = command("align-native", str(parties), str(exponent), query,
                          "1", "tcp", str(31_000 + i * 32), timeout=180)
            record = json.loads(out)
            if (record.get("verified") is not True or record.get("matches") != 32 or
                record.get("transport") != "tcp-loopback" or
                record.get("connection_count") != 2 * parties - 4):
                raise RuntimeError(f"TCP smoke failed for {parties} {query}")
            (args.output / f"{parties}-{query}.json").write_text(out, encoding="utf-8")
            print(out, end="", flush=True)
        code = 0
    else:
        code = subprocess.run([
            sys.executable, "-m", "bench.run", "--jobs", "1", "--threads", "1", "--tcp-port-base",
            "30000", "--network-metadata", str(evidence_path), "--output", str(args.output),
        ], check=False).returncode
    evidence["qdisc_after"] = json.loads(command("tc", "-j", "-s", "qdisc", "show", "dev", "lo"))
    evidence_path.write_text(json.dumps(evidence, indent=2) + "\n", encoding="utf-8")
    return code


if __name__ == "__main__":
    sys.exit(main())
