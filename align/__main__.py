"""Run a local correctness example from a JSON array of party inputs."""

import argparse
import json
from pathlib import Path

from .protocol import Query, run_local


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--input", required=True, type=Path)
    parser.add_argument("--query", required=True, choices=[query.value for query in Query])
    args = parser.parse_args()
    sets = json.loads(args.input.read_text(encoding="utf-8"))
    if not isinstance(sets, list):
        parser.error("input must be a JSON array of party inputs")
    result = run_local(sets, Query(args.query))
    print(json.dumps({
        "query": args.query,
        "receiver": "P1",
        "output": result.output,
        "offline_bytes": result.offline_bytes,
        "online_bytes": result.bytes_sent - result.offline_bytes,
        "total_bytes": result.bytes_sent,
    }, indent=2, ensure_ascii=False))


if __name__ == "__main__":
    main()
