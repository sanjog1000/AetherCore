"""Verify the core examples and smoke artifacts."""

import argparse
from collections import Counter
import csv
from math import isclose
from pathlib import Path

from analyze_policies import require_inputs


POLICIES = {"fifo", "locality", "contention", "queue-only", "sharing-only", "no-reuse", "contention-v2"}
UINT64 = (1 << 64) - 1


def read_csv(path):
    with path.open(encoding="utf-8", newline="") as source:
        return list(csv.DictReader(source))


def metadata(path):
    return {row["key"]: row["value"] for row in read_csv(path / "run.csv")}


def verify_smoke(path, config):
    settings = metadata(path)
    if settings["command"] != "smoke" or settings["build_type"] != config:
        raise ValueError(f"{path}: wrong command or build configuration")
    samples = read_csv(path / "samples.csv")
    expected = {
        ("standalone", "dependent_load", "4096"): 3, ("standalone", "dependent_load", "65536"): 3,
        ("standalone", "read", "262144"): 3, ("standalone", "write", "262144"): 3,
    }
    if settings["contention"] == "ran":
        expected.update({("baseline", "dependent_load", "4096"): 2, ("contended", "dependent_load", "4096"): 2})
    elif settings["contention"] != "skipped: fewer than two known allowed CPUs":
        raise ValueError(f"{path}: unknown smoke contention mode")
    if Counter((r["phase"], r["operation"], r["working_set_bytes"]) for r in samples) != expected:
        raise ValueError(f"{path}: incorrect smoke series or counts")
    order = sorted(samples, key=lambda row: int(row["measurement_order"]))
    if [int(row["measurement_order"]) for row in order] != list(range(1, len(order) + 1)):
        raise ValueError(f"{path}: invalid measurement order")
    if settings["contention"] == "ran" and [(r["phase"], r["sample_index"]) for r in order[-4:]] != [
            ("baseline", "1"), ("contended", "1"), ("contended", "2"), ("baseline", "2")]:
        raise ValueError(f"{path}: invalid contention pair order")
    for row in order:
        seconds = float(row["elapsed_seconds"])
        if row["operation"] == "dependent_load":
            recorded = (row["operation_count"], row["operation_unit"], row["bytes_processed"], row["unit"])
            expected_units = ("100000", "loads", "", "ns/access")
            metric = 1e4 * seconds
        else:
            recorded = (row["operation_count"], row["operation_unit"], row["bytes_processed"], row["unit"])
            expected_units = ("32", "passes", "8388608", "B/s")
            metric = 8388608 / seconds
        if seconds <= 0 or recorded != expected_units or not isclose(metric, float(row["value"]), rel_tol=1e-12):
            raise ValueError(f"{path}: incorrect smoke units, counts or rate")
    series = read_csv(path / "summary.csv")
    if len(series) != len(expected):
        raise ValueError(f"{path}: unexpected number of summary rows")
    print(f"{config} smoke: {len(samples)} samples, {len(series)} series; exact work counts and derived rates checked.")


def image_reference(side):
    """Independent reference using explicit clamped neighbors and integer sums."""
    state, pixels = 42, []
    for _ in range(side):
        row = []
        for _ in range(side):
            state = (state * 6364136223846793005 + 1442695040888963407) & UINT64
            row.append(max(0, (state >> 48) - 1024) // 16)
        pixels.append(row)

    columns = [(max(0, x - 1), x, min(side - 1, x + 1)) for x in range(side)]
    horizontal = [[row[left] + row[mid] + row[right] for left, mid, right in columns] for row in pixels]
    result_hash, total = 0xCBF29CE484222325, 0
    for y, middle in enumerate(horizontal):
        above = horizontal[max(0, y - 1)]
        below = horizontal[min(side - 1, y + 1)]
        for north, here, south in zip(above, middle, below):
            pixel = (north + here + south) // 9
            result_hash = ((result_hash ^ pixel) * 0x100000001B3) & UINT64
            total += pixel
    return result_hash, total


def verify_image(path, side, config, reference):
    output = path.with_suffix(".log").read_text(encoding="utf-8")
    if "All timed results matched sequential references." not in output:
        raise ValueError(f"{path}: missing exact pixel and aggregate verification")
    settings = metadata(path)
    if (settings["image_side"], settings["band_rows"], settings["seed"], settings["build_type"]) != (
            str(side), "8", "42", config):
        raise ValueError(f"{path}: wrong image size, seed or build configuration")
    expected_checksum, aggregate = reference
    bands = (side + 7) // 8
    signature = (3 * bands + 1, 5 * bands - 2, 4 * bands, expected_checksum)
    samples = read_csv(path / "samples.csv")
    if len(samples) != 14 or Counter((row["pair"], row["policy"]) for row in samples) != {
            (pair, policy): 1 for pair in ("1", "2") for policy in POLICIES}:
        raise ValueError(f"{path}: incomplete image policy coverage")
    for row in samples:
        if row["shape"] != "image" or tuple(int(row[key]) for key in ("tasks", "edges", "regions", "checksum")) != signature:
            raise ValueError(f"{path}: image shape or checksum mismatch")
    print(f"{config} {side}x{side} image: {len(samples)} verified samples, "
          f"checksum {expected_checksum}, independently computed sum {aggregate}.")


def output_inputs(directory):
    return [
        *(directory / f"{config}-pipeline.log" for config in ("release", "debug")),
        *(directory / f"{config}-{label}" / file
          for config in ("release", "debug") for label in ("smoke", "image-small", "image-large")
          for file in ("run.csv", "samples.csv", *(("summary.csv",) if label == "smoke" else ()))),
        *(directory / f"{config}-image-{size}.log" for config in ("release", "debug") for size in ("small", "large")),
    ]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    inputs = parser.add_mutually_exclusive_group(required=True)
    inputs.add_argument("--evidence-root", type=Path, help="bundle with docs/validation/windows-historical")
    inputs.add_argument("--captures", type=Path, help="directory of newly captured example outputs")
    args = parser.parse_args()
    evidence = args.captures or args.evidence_root / "docs/validation/windows-historical"
    require_inputs(parser, output_inputs(evidence))
    sizes = {"small": 67, "large": 1024}
    references = {size: image_reference(size) for size in sizes.values()}
    for kind in ("release", "debug"):
        config = kind.title()
        pipeline = (evidence / f"{kind}-pipeline.log").read_text(encoding="utf-8")
        if "tasks=4 edges=4 workers=2 result=63 expected=63" not in pipeline.splitlines():
            raise ValueError(f"{config}: wrong dependent pipeline output")
        print(f"{config} dependent pipeline: exact result 63.")
        verify_smoke(evidence / f"{kind}-smoke", config)
        for label, size in sizes.items():
            verify_image(evidence / f"{kind}-image-{label}", size, config, references[size])


if __name__ == "__main__":
    main()
