#!/usr/bin/env python3
"""Replay leaderboard seeds through exact mode and combine feature rows."""

import argparse
import csv
import subprocess
import tempfile
from pathlib import Path


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--input", required=True, type=Path)
    parser.add_argument("--output", required=True, type=Path)
    parser.add_argument("--exe", type=Path, default=Path("build/r125_island_finder.exe"))
    parser.add_argument("--radius", type=int, default=2)
    parser.add_argument("--min-blocks", type=int, default=20)
    parser.add_argument("--limit", type=int, default=0)
    parser.add_argument("--density", action="store_true")
    args = parser.parse_args()

    with args.input.open(newline="", encoding="utf-8") as handle:
        seeds = [int(row["seed"]) for row in csv.DictReader(handle)]
    if args.limit:
        seeds = seeds[:args.limit]

    combined = []
    with tempfile.TemporaryDirectory(prefix="r125-features-") as temp_name:
        temp = Path(temp_name)
        for index, seed in enumerate(seeds, 1):
            feature_path = temp / "features.csv"
            result_path = temp / "islands.csv"
            command = [str(args.exe), str(seed), "1", str(args.radius), str(args.min_blocks),
                       "--threads", "1", "--top", "100", "--filter", "exact",
                       "--csv", str(result_path), "--collect", str(feature_path),
                       "--checkpoint-every", "0"]
            if args.density:
                command.append("--collect-density")
            subprocess.run(command, check=True)
            with feature_path.open(newline="", encoding="utf-8") as handle:
                combined.extend(csv.DictReader(handle))
            print(f"replayed {index}/{len(seeds)} seed={seed}")

    if not combined:
        raise SystemExit("input contained no seeds")
    with args.output.open("w", newline="", encoding="utf-8") as handle:
        writer = csv.DictWriter(handle, fieldnames=combined[0].keys(), lineterminator="\n")
        writer.writeheader()
        writer.writerows(combined)
    print(f"wrote {len(combined)} rows to {args.output}")


if __name__ == "__main__":
    main()
