"""Validate the Beaver pilot and export its measured phase costs."""
import argparse
import csv
import itertools
import json
from pathlib import Path

PARTIES = (3, 5, 10)
QUERIES = ("intersection", "difference")


def read(path):
    return json.loads(path.read_text(encoding="utf-8"))


def verify(root, profile, exponents):
    folder = root / profile
    manifest = read(folder / "manifest.json")
    mode = manifest.get("reconstruction")
    matrix = list(itertools.product(PARTIES, exponents, QUERIES))
    if (mode not in ("beaver", "prepared") or
        list(map(tuple, manifest["cases"])) != matrix or
        read(folder / "summary.json") != {"expected": len(matrix), "verified": len(matrix), "failures": {}}):
        raise ValueError(f"{profile} has an incomplete or mismatched matrix")
    rows = []
    for parties, exponent, query in matrix:
        case = f"m{parties:02d}-p{exponent:02d}-{query}"
        record = read(folder / f"{case}.json")
        roles = record["roles"]
        if len(roles) != parties or not roles[0]["verified"] or roles[0]["matches"] != (1 << exponent) // 8:
            raise ValueError(f"{case} did not pass the oracle")
        expected_triple_roles = (1, 2, parties)
        triple_roles = tuple(role["party"] for role in roles if "triple_preprocessing" in role)
        if triple_roles != expected_triple_roles or any(r["reconstruction"] != mode for r in roles):
            raise ValueError(f"{case} did not run the agreed protocol")
        for phase in ("offline", "online"):
            stats = [role[phase] for role in roles]
            agg = record["aggregates"][phase]
            expected = {
                "last_party_wall_seconds": max(r["wall_seconds"] for r in stats),
                "p1_wall_seconds": stats[0]["wall_seconds"],
                "cpu_seconds": sum(r["cpu_seconds"] for r in stats),
                "tx_bytes": sum(r["tx_bytes"] for r in stats),
            }
            if "max_party_cpu_seconds" in agg:
                expected["max_party_cpu_seconds"] = max(r["cpu_seconds"] for r in stats)
            if agg != expected or expected["tx_bytes"] != sum(r["rx_bytes"] for r in stats):
                raise ValueError(f"{case}: inconsistent {phase} summary")
            for i, role in enumerate(roles):
                own = role[phase]
                if (i + 1 != role["party"] or own["tx_bytes"] != sum(own["sent_to"]) or
                    own["rx_bytes"] != sum(other["sent_to"][i] for other in stats)):
                    raise ValueError(f"{case}: inconsistent party-level byte accounting")
        offline, online = (record["aggregates"][phase] for phase in ("offline", "online"))
        triple = [role["triple_preprocessing"] for role in roles if "triple_preprocessing" in role]
        rows.append({
            "profile": profile, "parties": parties, "exponent": exponent, "query": query,
            "reconstruction": mode,
            "shaping_scope": manifest["network"].get("shaping_scope", "offline_and_online"),
            "offline_seconds": offline["last_party_wall_seconds"],
            "online_output_seconds": online["p1_wall_seconds"],
            "online_all_party_seconds": online["last_party_wall_seconds"],
            "offline_plus_online_output_seconds": offline["last_party_wall_seconds"] + online["p1_wall_seconds"],
            "offline_cpu_seconds": offline["cpu_seconds"], "online_cpu_seconds": online["cpu_seconds"],
            "max_party_offline_cpu_seconds": max(role["offline"]["cpu_seconds"] for role in roles),
            "offline_tx_bytes": offline["tx_bytes"], "online_tx_bytes": online["tx_bytes"],
            "total_tx_bytes": offline["tx_bytes"] + online["tx_bytes"],
            "triple_tx_bytes": sum(r["tx_bytes"] for r in triple),
            "triple_cpu_seconds": sum(r["cpu_seconds"] for r in triple),
            "longest_party_triple_seconds": max(r["wall_seconds"] for r in triple),
        })
    return rows


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("run", type=Path)
    parser.add_argument("output", type=Path)
    parser.add_argument("--full-scale", action="store_true")
    args = parser.parse_args()
    exponents = tuple(range(16, 21)) if args.full_scale else (10, 12)
    rows = [row for profile in ("lan", "wan") for row in verify(args.run, profile, exponents)]
    with args.output.open("w", newline="", encoding="utf-8") as f:
        writer = csv.DictWriter(f, fieldnames=list(rows[0]))
        writer.writeheader()
        writer.writerows(rows)
    for row in rows:
        if row["parties"] == 10 and row["exponent"] == exponents[-1]:
            print(row)
