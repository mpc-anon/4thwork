"""Check an online-shaped experiment and publish the online cost tables."""
import argparse
import csv
from pathlib import Path

from verify_beaver_pilot import QUERIES, read, verify


def write_rows(path, rows):
    with path.open("w", encoding="utf-8", newline="") as file:
        writer = csv.DictWriter(file, fieldnames=list(rows[0]))
        writer.writeheader()
        writer.writerows(rows)


def online_rows(run, exponents):
    by_case, by_party = [], []
    image_ids = set()
    modes = set()
    for profile in ("lan", "wan"):
        folder = run / profile
        manifest = read(folder / "manifest.json")
        network = read(run / f"{profile}-network.json")
        if (network.get("shaping_scope") != "online_only" or
            manifest["network"] != {k: v for k, v in network.items() if k != "qdisc_after"} or
            not network.get("qdisc_after")):
            raise ValueError(f"{profile} did not finish under the expected shaping scope")
        image_ids.add(manifest["image_id"])
        modes.add(manifest["reconstruction"])
        for phase_record in verify(run, profile, exponents):
            parties = phase_record["parties"]
            exponent = phase_record["exponent"]
            query = phase_record["query"]
            detail = read(folder / f"m{parties:02d}-p{exponent:02d}-{query}.json")
            roles = detail["roles"]
            p1 = roles[0]["online"]
            key = {"profile": profile, "parties": parties, "exponent": exponent, "query": query,
                   "reconstruction": manifest["reconstruction"]}
            by_case.append({
                **key,
                "elements_per_party": 1 << exponent,
                "p1_online_seconds": phase_record["online_output_seconds"],
                "all_party_online_seconds": phase_record["online_all_party_seconds"],
                "online_cpu_seconds": phase_record["online_cpu_seconds"],
                "max_party_online_cpu_seconds": max(r["online"]["cpu_seconds"] for r in roles),
                "online_tx_bytes": phase_record["online_tx_bytes"],
                "p1_online_tx_bytes": p1["tx_bytes"],
                "p1_online_rx_bytes": p1["rx_bytes"],
                "p1_online_comm_bytes": p1["tx_bytes"] + p1["rx_bytes"],
            })
            for role in roles:
                online = role["online"]
                by_party.append({
                    **key, "party": role["party"],
                    **{k: online[k] for k in ("wall_seconds", "cpu_seconds", "tx_bytes", "rx_bytes")},
                })
    if len(image_ids) != 1 or not next(iter(image_ids)).startswith("sha256:"):
        raise ValueError("LAN and WAN must use the same recorded image")
    if len(modes) != 1:
        raise ValueError("LAN and WAN must use the same reconstruction mode")
    return by_case, by_party


if __name__ == "__main__":
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("run", type=Path)
    p.add_argument("output", type=Path)
    p.add_argument("--pilot", action="store_true", help="verify the 2^10 and 2^12 pilot")
    args = p.parse_args()
    exponents = (10, 12) if args.pilot else tuple(range(16, 21))
    cases, parties = online_rows(args.run, exponents)
    args.output.mkdir(parents=True, exist_ok=True)
    write_rows(args.output / "online-costs.csv", cases)
    write_rows(args.output / "online-per-party.csv", parties)
    print(f"Validated {len(cases)} cases and {len(parties)} party records.")
    for row in cases:
        if row["parties"] == 10 and row["exponent"] == exponents[-1] and row["query"] in QUERIES:
            print(row)
