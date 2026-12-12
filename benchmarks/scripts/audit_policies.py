"""Independently verify archived Round 4 primary comparisons and replay the original analysis."""

import argparse
from collections import Counter, deque
import csv
from datetime import datetime, timedelta
from decimal import Decimal, getcontext
from itertools import combinations
import json
from pathlib import Path
from statistics import median
import subprocess
import sys

from analyze_policies import require_inputs, session_inputs


ROOT = Path(__file__).resolve().parents[2]
TABLES = ROOT / "benchmarks/results"
POLICIES = ("fifo", "locality", "contention", "queue-only", "sharing-only", "no-reuse", "contention-v2")
SESSIONS = ("session-a", "session-b")
BLOCKS = 14
LIMIT = Decimal("1.05")
TOLERANCE = Decimal("5e-13")

getcontext().prec = 50


def require(condition, message):
    if not condition:
        raise ValueError(message)


def read_csv(path):
    with path.open(encoding="utf-8", newline="") as source:
        return list(csv.DictReader(source))


def protocol_tables():
    """Read the independent specification directly from the pre-run protocol."""
    plans, cases = {}, {}
    parsing = None
    for line in (ROOT / "benchmarks/protocol.md").read_text(encoding="utf-8").splitlines():
        if line.startswith("| Plan |"):
            parsing = plans
        elif line.startswith("| ID |"):
            parsing = cases
        elif parsing is not None and not line.startswith("| ---"):
            if not line.startswith("|"):
                parsing = None
                continue
            cells = [cell.strip() for cell in line.strip("|").split("|")]
            parsing[cells[0]] = tuple(cells[1:])
    require(len(plans) == 4 and len(cases) == 19, "wrong protocol matrix dimensions")
    require(list(cases)[:4] == ["dev-compute", "dev-adverse", "dev-smt", "dev-four"] and
            not any(name.startswith("dev-") for name in list(cases)[4:]), "wrong development/held-out split")
    aliases = {"Four": "Four distinct cores", "SMT A": "SMT A", "SMT B": "SMT B", "Single": "Single"}
    return cases, {key: plans[value][0].split(",") for key, value in aliases.items()}


def read_samples(directory, shape, cpus):
    mapping = {(r["policy"], r["worker"]): (r["requested_cpu"], r["startup_observed_cpu"], r["status"])
               for r in read_csv(directory / "placements.csv")}
    require(mapping == {(p, str(w)): (cpu, cpu, "pinned")
                        for p in POLICIES for w, cpu in enumerate(cpus)}, f"{directory}: worker mapping")
    metadata = {r["key"]: r["value"] for r in read_csv(directory / "run.csv")}
    require(metadata["shape"] == shape and metadata["placement"] == "explicit" and
            metadata["build_type"] == "Release" and metadata["tracing"] == "off" and
            int(metadata["pairs"]) == BLOCKS and int(metadata["workers"]) == len(cpus),
            f"{directory}: unmatched run settings")
    samples = read_csv(directory / "samples.csv")
    require(len(samples) == BLOCKS * len(POLICIES), f"{directory}: incomplete policy blocks")
    signatures, times = set(), {}
    for position, row in enumerate(samples):
        block, slot = divmod(position, len(POLICIES))
        rotation = deque(POLICIES)
        rotation.rotate(-block)
        order = list(rotation)
        if block >= len(POLICIES):
            order[1:] = reversed(order[1:])
        policy = order[slot]
        require(int(row["order"]) == position + 1 and int(row["pair"]) == block + 1 and
                row["shape"] == shape and row["policy"] == policy and int(row["workers"]) == len(cpus),
                f"{directory}: unexpected chronological sample at row {position + 1}")
        checksum = row["checksum"]
        require(checksum.isascii() and checksum.isdecimal() and int(checksum) < 2**64,
                f"{directory}: invalid exact checksum")
        signatures.add(tuple(int(row[k]) for k in ("tasks", "edges", "regions", "checksum")))
        elapsed = Decimal(row["elapsed_seconds"])
        require(elapsed.is_finite() and elapsed > 0, f"{directory}: invalid elapsed time")
        close(Decimal(row["tasks"]) / elapsed, row["tasks_per_second"], f"{directory}: throughput")
        times.setdefault(policy, []).append(elapsed)
    require(len(signatures) == 1, f"{directory}: mismatched graph or checksum")
    return metadata, signatures.pop(), times


def close(actual, archived, label):
    recorded = Decimal(archived)
    require(recorded.is_finite() and abs(actual - recorded) <=
            TOLERANCE * max(Decimal(1), abs(actual)), f"{label}: recomputed {actual}, archived {recorded}")


def center(values):
    middle = median(values)
    return middle, median([abs(value - middle) for value in values])


def ratios(times, baseline, variant):
    return [left / right for left, right in zip(times[baseline], times[variant])]


def repeatable(first, second):
    # Compute the median in the nominated direction. With an even block count,
    # the median of reciprocal ratios can differ from the reciprocal median.
    return all(median(values) >= LIMIT and sum(value > 1 for value in values) >= 11
               for values in (first, second))


def audit_independent(data_root):
    cases, plans = protocol_tables()
    data = {}
    sessions = {}
    for session in SESSIONS:
        directory = data_root / session
        sessions[session] = json.loads((directory / "session.json").read_text(encoding="utf-8"))
        order = list(cases) if session == SESSIONS[0] else list(reversed(cases))
        require(sessions[session]["configuration_order"] == order, f"{session}: configuration order")
        data[session] = {name: read_samples(directory / name, cases[name][0], plans[cases[name][1]])
                         for name in order}
    first, second = (sessions[session] for session in SESSIONS)
    require(first["host"] == second["host"] and first["platform"] == second["platform"] and
            first["executable_sha256"] == second["executable_sha256"] and
            datetime.fromisoformat(second["started_utc"]) - datetime.fromisoformat(first["finished_utc"]) >=
            timedelta(minutes=10), "primary session separation or binary identity differs")

    archived_pairs = read_csv(TABLES / "comparisons.csv")
    pairs = {(r["config"], r["baseline"], r["variant"]): r for r in archived_pairs}
    archived_elapsed = read_csv(TABLES / "elapsed.csv")
    elapsed = {(r["config"], r["session"].lower(), r["policy"]): r for r in archived_elapsed}
    require(len(pairs) == len(archived_pairs) == 399 and len(elapsed) == len(archived_elapsed) == 266,
            "missing or duplicate summary rows")
    result, differences = {}, []
    for case in cases:
        a, b = [data[s][case] for s in SESSIONS]
        require(a[1] == b[1] and
                {k: v for k, v in a[0].items() if k != "started_utc"} ==
                {k: v for k, v in b[0].items() if k != "started_utc"}, f"{case}: unmatched editions or graph")
        for label, (_, (tasks, _, _, checksum), times) in zip(("a", "b"), (a, b)):
            for policy in POLICIES:
                row = elapsed[case, label, policy]
                require(int(row["tasks"]) == tasks and row["checksum"] == str(checksum),
                        f"{case}/{label}/{policy}: task count or exact checksum")
                mid, mad = center(times[policy])
                deltas = [value - fifo for value, fifo in zip(times[policy], times["fifo"])]
                for key, value in (("median_s", mid), ("mad_s", mad), ("tasks_per_s", tasks / mid),
                                   ("median_delta_from_fifo_ns_per_task", median(deltas) * 10**9 / tasks)):
                    close(value, row[key], f"{case}/{label}/{policy}: {key}")
        for baseline, variant in combinations(POLICIES, 2):
            row = pairs[case, baseline, variant]
            forward, reverse = [], []
            for label, (_, _, times) in zip(("a", "b"), (a, b)):
                values = ratios(times, baseline, variant)
                center_value, mad = center(values)
                forward.append(values)
                reverse.append(ratios(times, variant, baseline))
                for field, value in (("median", center_value), ("mad", mad),
                                     ("min", min(values)), ("max", max(values))):
                    close(value, row[f"{label}_{field}"], f"{case}/{baseline}/{variant}/{label}: {field}")
                require(int(row[f"{label}_variant_wins"]) == sum(v > 1 for v in values) and
                        int(row[f"{label}_baseline_wins"]) == sum(v < 1 for v in values),
                        f"{case}/{baseline}/{variant}/{label}: block win counts")
            close(abs(median(forward[0]) - median(forward[1])), row["between_session_median_range"], case)
            direction = "variant" if repeatable(*forward) else "baseline" if repeatable(*reverse) else "mixed"
            if direction != row["agreement"]:
                differences.append((case, baseline, variant, row["agreement"], direction))
            result[case, baseline, variant] = forward, reverse, direction

    print("# Round 5.1 independent Round 4 audit\n")
    print("Validated 3,724 samples in 532 complete policy blocks, 19 configurations, two sessions,")
    print("seven policies, 266 elapsed rows and 399 paired rows using the original CSV text.")
    print("The protocol marks four cases as development and 15 as held out. "
          "Placement and exact graph checksums agree within each case.\n")
    print("Reverse agreement uses medians recomputed in that direction. An even number of blocks can make")
    print("the reciprocal of the forward median differ from the correctly reversed median.")
    print(f"Changed classifications with the direct calculation: {len(differences)}.")
    for difference in differences:
        print("- " + " / ".join(difference))
    require(not differences, "Independent agreement classifications differ")
    counts = Counter(direction for _, _, direction in result.values())
    print(f"Agreement totals: {counts['variant']} variant, {counts['baseline']} baseline, {counts['mixed']} mixed.\n")
    print("| Case | Baseline | Variant | Session A median ± MAD (wins) | Session B median ± MAD (wins) | Agreement |")
    print("| --- | --- | --- | ---: | ---: | --- |")
    headlines = [
        ("short-four", "contention", "contention-v2"),
        ("short-four", "fifo", "contention"),
        ("small-smt", "fifo", "contention-v2"),
        ("image-fine", "fifo", "contention-v2"),
        ("dev-adverse", "fifo", "no-reuse"),
        ("dev-adverse", "contention", "no-reuse"),
    ]
    headlines.extend(("adverse-wide", "fifo", policy) for policy in POLICIES[1:])
    for case, baseline, variant in headlines:
        forward, _, direction = result[case, baseline, variant]
        cells = []
        for values in forward:
            mid, mad = center(values)
            cells.append(f"{mid:.4f} ± {mad:.4f} ({sum(v > 1 for v in values)}/14)")
        print(f"| {case} | {baseline} | {variant} | {' | '.join(cells)} | {direction} |")


def replay(destination, evidence):
    command = [sys.executable, "-B", str(Path(__file__).with_name("analyze_policies.py")), "--evidence-root", str(evidence), "--csv", str(destination)]
    comparison = subprocess.check_output(command, cwd=ROOT)
    (destination / "COMPARISON.md").write_bytes(comparison)
    frozen = {"COMPARISON.md": evidence / "benchmarks/analysis/policy-summary.md",
              "comparisons.csv": TABLES / "comparisons.csv", "elapsed.csv": TABLES / "elapsed.csv"}
    for name, archived_name in frozen.items():
        regenerated = (destination / name).read_bytes()
        archived = archived_name.read_bytes()
        if name == "COMPARISON.md":
            # The analyzer writes Markdown to stdout using platform line endings.
            regenerated = regenerated.replace(b"\r\n", b"\n")
            archived = archived.replace(b"\r\n", b"\n")
        require(regenerated == archived, f"original analysis replay differs for {name}")
    print("\nThe original analyzer regenerated both CSVs byte for byte and the Markdown with equivalent line endings.")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--evidence-root", type=Path, required=True,
                        help="external bundle with both raw policy sessions and the frozen Markdown table")
    parser.add_argument("--regenerated", type=Path, required=True, help="fresh directory for analyzer replay")
    args = parser.parse_args()
    evidence = args.evidence_root.resolve()
    target = args.regenerated.resolve()
    if target.exists() or target.is_relative_to(ROOT) or target.is_relative_to(evidence):
        parser.error("--regenerated must be a new directory outside the checkout and evidence bundle")
    data_root = evidence / "benchmarks/results/policy-comparison"
    require_inputs(parser, [evidence / "benchmarks/analysis/policy-summary.md",
                            *(path for name in SESSIONS for path in session_inputs(data_root / name))])
    sys.stdout.reconfigure(encoding="utf-8")
    audit_independent(data_root)
    replay(target, evidence)


if __name__ == "__main__":
    main()
