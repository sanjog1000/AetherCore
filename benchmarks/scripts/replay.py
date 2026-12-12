"""Recheck the frozen evidence without running any workload."""
import argparse
import csv
import json
from collections import defaultdict
from math import isclose
from pathlib import Path
from runpy import run_path
from statistics import median
import subprocess
import sys

from analyze_policies import contention_inputs, require_inputs, session_inputs
from analyze_dispatch import dispatch_inputs
from verify_outputs import output_inputs

ROOT = Path(__file__).resolve().parents[2]
TABLES = ROOT / "benchmarks/results"
SCRIPTS = Path(__file__).resolve().parent
CP = ROOT / "experiments/critical-path"


def require(ok, context):
    if not ok:
        raise ValueError(f"Evidence mismatch in {context}")


def rows(path):
    with path.open(newline="", encoding="utf-8") as source:
        return list(csv.DictReader(source))


def check_stats(values, row, fields, path):
    center = median(values)
    numbers = center, median(abs(x - center) for x in values), min(values), max(values)
    for key, value in zip(fields, numbers, strict=True):
        require(isclose(float(row[key]), value, rel_tol=1e-12, abs_tol=1e-18), (path, key))


def early_benchmarks(results):
    schemas = [
        ("phase operation working_set_bytes", "sample_count", "median mad min max", 156, 26),
        ("shape mode workers", "sample_count", "median_elapsed_seconds mad_elapsed_seconds "
         "min_elapsed_seconds max_elapsed_seconds", 202, 26),
        ("shape policy", "samples", "median_seconds mad_seconds min_seconds max_seconds", 320, 34),
    ]
    categories = ("cpu-characterization", "executor-baseline", "locality")
    pairs = 0
    for category, (keys, count, fields, expected, summaries) in zip(categories, schemas, strict=True):
        root = results / category
        total = checked = 0
        for path in sorted(root.glob("*/samples.csv")):
            groups = defaultdict(list)
            checksums = defaultdict(set)
            blocks = defaultdict(dict)
            for row in rows(path):
                seconds = float(row["elapsed_seconds"])
                require(seconds > 0, path)
                value = seconds
                if category == "cpu-characterization":
                    rate = (seconds * 1e9 / int(row["operation_count"]) if row["operation"] == "dependent_load"
                            else int(row["bytes_processed"]) / seconds)
                    value = float(row["value"])
                    require(isclose(rate, value, rel_tol=1e-12), path)
                else:
                    checksums[row["shape"]].add(int(row["checksum"]))
                    require(isclose(int(row["tasks"]) / seconds, float(row["tasks_per_second"]),
                                    rel_tol=1e-12), path)
                if category == "locality":
                    block = blocks[row["shape"], row["pair"]]
                    require(row["policy"] not in block, path)
                    block[row["policy"]] = seconds
                groups[tuple(row[k] for k in keys.split())].append(value)
                total += 1
            require(all(len(group) == 1 for group in checksums.values()), path)
            for row in rows(path.with_name("summary.csv")):
                values = groups.pop(tuple(row[k] for k in keys.split()))
                require(len(values) == int(row[count]), path)
                check_stats(values, row, fields.split(), path)
                checked += 1
            require(not groups, path)
            if category == "locality":
                for row in rows(path.with_name("paired.csv")):
                    ratios = [b["fifo"] / b["locality"] for (shape, _), b in blocks.items()
                              if shape == row["shape"]]
                    require(len(ratios) == int(row["pairs"]), path)
                    check_stats(ratios, row, ["median_fifo_over_locality", "mad_ratio", "min_ratio", "max_ratio"], path)
                    require(sum(x > 1 for x in ratios) == int(row["locality_faster_pairs"]) and
                            sum(x < 1 for x in ratios) == int(row["fifo_faster_pairs"]), path)
                    pairs += 1
        require((total, checked) == (expected, summaries), root)
        print(f"{category} checked {total} samples and {checked} summaries")
    require(pairs == 17, "Locality pairs")


def run(script, *args):
    return subprocess.check_output([sys.executable, "-X", "utf8", "-B", script, *args], cwd=ROOT)


def compare(path, original):
    a, b = path.read_bytes(), original.read_bytes()
    if original.suffix == ".md":
        a, b = (v.replace(b"\r\n", b"\n") for v in (a, b))
    require(a == b, original)
    print("Matched", original.name)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--out", required=True, type=Path, help="new directory outside the checkout and evidence bundle")
    parser.add_argument("--evidence-root", required=True, type=Path, help="external bundle with the original benchmark and validation directories")
    parser.add_argument("--experiment", action="store_true", help="also replay the isolated experiment")
    args = parser.parse_args()
    out = args.out.resolve()
    evidence = args.evidence_root.resolve()
    if out.exists() or out.is_relative_to(ROOT) or out.is_relative_to(evidence):
        parser.error("--out must be a new directory outside the checkout and evidence bundle")
    results = evidence / "benchmarks/results"
    policy = results / "policy-comparison"
    analysis = evidence / "benchmarks/analysis"
    cp_evidence = evidence / "experiments/critical-path/evidence"
    experiment_files = ("SUMMARY.md", "comparisons.csv", "preparation-costs.csv", "cost-sensitivity.csv",
                        "trace-overhead.csv")
    early_cases = {
        "cpu-characterization": ("bandwidth-cache", "bandwidth-large", "contention-other-cache",
                                 "contention-shared-llc", "contention-smt", "contention-two-workers", "latency", "smoke"),
        "executor-baseline": ("compute-long", "compute-long-repeat", "graph-workloads"),
        "locality": ("four-distinct-cores", "four-distinct-cores-repeat", "four-distinct-cores-no-hints",
                     "single-worker", "four-distinct-cores-traced"),
    }
    inputs = [
        *(analysis / name for name in ("policy-summary.md", "contention-audit.md", "independent-policy-audit.md")),
        *session_inputs(policy / "session-a"), *session_inputs(policy / "session-b"),
        *contention_inputs(results),
        *dispatch_inputs(policy / "pre-refinement-traces", policy / "post-refinement-traces",
                         results / "contention/smt-all-traced"),
        *output_inputs(evidence / "docs/validation/windows-historical"),
        *(results / group / case / name for group, cases in early_cases.items() for case in cases
          for name in ("samples.csv", "summary.csv", *(("paired.csv",) if group == "locality" else ()))),
    ]
    if args.experiment:
        inputs.extend(cp_evidence / "analysis" / name for name in experiment_files)
        matrix = json.loads((CP / "matrix.json").read_text(encoding="utf-8"))
        check_inputs = run_path(str(CP / "analyze.py"))["check_inputs"]
        check_inputs(parser, cp_evidence / "results", cp_evidence / "PROTOCOL.md", matrix, False)
    require_inputs(parser, inputs)
    flag = ("--evidence-root", evidence)
    print(run(ROOT / "tools/verify_evidence.py", *flag).decode().strip())
    early_benchmarks(results)
    out.mkdir(parents=True)
    for name, expected, command in (
        ("contention-audit.md", analysis / "contention-audit.md", (SCRIPTS / "analyze_policies.py", "--audit")),
        ("diagnostics.md", TABLES / "diagnostics.md", (SCRIPTS / "analyze_dispatch.py",)),
    ):
        (out / name).write_bytes(run(*command, *flag))
        compare(out / name, expected)
    audit = run(SCRIPTS / "audit_policies.py", *flag, "--regenerated", out / "primary")
    (out / "audit.txt").write_bytes(audit)
    for name in ("elapsed.csv", "comparisons.csv"):
        compare(out / "primary" / name, TABLES / name)
    compare(out / "primary/COMPARISON.md", analysis / "policy-summary.md")
    saved = analysis / "independent-policy-audit.md"
    require([s for s in audit.decode().splitlines() if s.startswith("|")] ==
            [s for s in saved.read_text(encoding="utf-8").splitlines() if s.startswith("|")], saved)
    print("Matched the independent policy audit headline table")
    print(run(SCRIPTS / "verify_outputs.py", *flag).decode().strip())
    if args.experiment:
        run(CP / "analyze.py", *flag, "--out", out / "experiment")
        for name in experiment_files:
            compare(out / "experiment" / name, cp_evidence / "analysis" / name)


if __name__ == "__main__":
    try:
        main()
    except subprocess.CalledProcessError as exc:
        raise SystemExit(f"Evidence replay stopped because a validation command failed (exit {exc.returncode}).")
