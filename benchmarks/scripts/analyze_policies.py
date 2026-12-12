"""Validate and summarize the archived AetherCore policy comparisons."""

import argparse
import csv
from datetime import datetime, timedelta
from itertools import combinations
import json
import math
import sys
from pathlib import Path
from statistics import median

from run_policy_matrix import MATRIX, PLANS, POLICIES, validate_plans

ROOT = Path(__file__).resolve().parents[2]
CONTENTION_RUNS = {
    "four": "four-distinct-cores", "four-repeat": "four-distinct-cores-repeat", "one": "single-worker",
    "siblings": "smt-pressure", "siblings-repeat": "smt-pressure-repeat",
    "diagnostic": "smt-all-traced", "diagnostic-off": "smt-all-untraced",
    "adverse-trace": "four-core-adverse-traced",
}
R3_SHAPES = ("mixed", "adverse", "pressure", "compute", "uneven", "nohint")
R2_SHAPES = ("reuse", "compute", "mixed", "adverse")
R3_RUNS = {
    "four": ("four", "all", 12, 64, "off"),
    "four-repeat": ("four", "all", 12, 64, "off"),
    "one": ("one", "all", 12, 64, "off"),
    "siblings": ("smt-a", "pressure", 12, 64, "off"),
    "siblings-repeat": ("smt-a", "pressure", 12, 64, "off"),
    "diagnostic": ("smt-a", "all", 4, 8, "on"),
    "diagnostic-off": ("smt-a", "all", 4, 8, "off"),
    "adverse-trace": ("four", "adverse", 4, 64, "on"),
}
HISTORICAL = {
    "mixed": 16167119194789918902, "nohint": 16167119194789918902,
    "adverse": 8277670419377559013, "pressure": 16926656472509909462,
    "compute": 17546167270620471743, "uneven": 12192400306887498533,
}
SAMPLE_FIELDS = ("order", "shape", "pair", "policy", "workers", "tasks", "edges",
                 "regions", "elapsed_seconds", "tasks_per_second", "checksum")
DEFAULTS = {"region_groups": "4", "steps": "64", "region_bytes": "524288",
            "loads": "16384", "compute_rounds": "256", "seed": "42", "hints": "on"}
RUN_KEYS = {"regions": "region_groups", "bytes": "region_bytes", "compute": "compute_rounds",
            "image-side": "image_side", "band-rows": "band_rows"}


def require(test, message):
    if not test:
        raise ValueError(message)


def rows(path, fields=()):
    with path.open(newline="", encoding="utf-8") as source:
        reader = csv.DictReader(source)
        require(reader.fieldnames and len(set(reader.fieldnames)) == len(reader.fieldnames)
                and set(fields) <= set(reader.fieldnames), f"{path}: invalid header")
        table = list(reader)
        require(table and all(None not in row and None not in row.values() for row in table),
                f"{path}: no rows or malformed CSV")
        return table


def signature(shape, config):
    steps, groups = int(config["steps"]), int(config["region_groups"])
    if shape == "image":
        side, band_rows = int(config["image_side"]), int(config["band_rows"])
        bands = (side + band_rows - 1) // band_rows
        return 3 * bands + 1, 5 * bands - 2, 4 * bands
    if shape in {"mixed", "nohint"}:
        return 4 * steps * groups, (5 * steps - 1) * groups, groups
    if shape in {"pressure", "pressure-mixed"}:
        return 3 * steps, 4 * steps - 2, 2 if shape == "pressure" else 1
    if shape in {"adverse", "uneven"}:
        return (groups + 1) * steps, (groups + 1) * steps - 1, 2
    if shape == "adverse-wide":
        return (groups + 2) * steps, (groups + 3) * steps - 2, 2
    if shape in {"compute", "reuse"}:
        return steps * groups, 0, 0 if shape == "compute" else groups
    raise ValueError(f"unexpected shape {shape}")


def read_run(directory, policies, plan, shape, count, tracing, parameters):
    worker_cpus = PLANS[plan].split(",")
    metadata = rows(directory / "run.csv", ("key", "value"))
    config = {row["key"]: row["value"] for row in metadata}
    expected = {
        "schema_version": str({2: 1, 6: 2, 7: 3}[len(policies)]),
        "build_type": "Release", "workers": str(len(worker_cpus)), "shape": shape, "pairs": str(count),
        "placement": "explicit", "tracing": tracing, "warmups_per_policy_per_shape": "1",
        "clock": "std::chrono::steady_clock", "timed_interval": "executor run setup through wait",
        "policy_order": {
            2: "alternating FIFO first on odd pairs",
            6: "cyclic rotations with alternating direction every six blocks",
            7: "cyclic rotations with alternating direction every policy count blocks",
        }[len(policies)],
        **parameters,
    }
    for key, value in expected.items():
        require(config.get(key) == value, f"{directory}: {key}={config.get(key)!r}, expected {value}")
    require(len(metadata) == len(config) and bool(config["compiler"]) and bool(config["project_version"]),
            f"{directory}: duplicate or missing configuration")

    placement = rows(directory / "placements.csv",
                     ("policy", "worker", "requested_cpu", "status", "startup_observed_cpu"))
    actual = [(r["policy"], int(r["worker"]), r["requested_cpu"], r["status"], r["startup_observed_cpu"])
              for r in placement]
    required = [(p, w, cpu, "pinned", cpu) for p in policies for w, cpu in enumerate(worker_cpus)]
    require(actual == required, f"{directory}: mapping or affinity mismatch")
    if len(policies) > 2:
        variants = rows(directory / "variants.csv",
                        ("variant", "policy", "queue_delay", "sharing", "region_reuse", "max_bypasses"))
        scores = [("", "", "", ""), ("", "", "", ""), ("1", "1", "1", "4"), ("1", "0", "1", "4"),
                  ("0", "1", "1", "4"), ("1", "1", "0", "4"), ("1", "1", "1", "4")]
        wanted = [(p, p if p in {"fifo", "locality", "contention-v2"} else "contention", scores[i])
                  for i, p in enumerate(policies)]
        got = [(r["variant"], r["policy"], (r["queue_delay"], r["sharing"], r["region_reuse"], r["max_bypasses"]))
               for r in variants]
        require(got == wanted, f"{directory}: unexpected scoring configuration")

    samples = rows(directory / "samples.csv", SAMPLE_FIELDS)
    shape_list = (R2_SHAPES if len(policies) == 2 else R3_SHAPES) if shape == "all" else (shape,)
    require(len(samples) == len(shape_list) * count * len(policies), f"{directory}: wrong sample count")
    result = {}
    cursor = 0
    for name in shape_list:
        blocks = []
        checksums = set()
        for block in range(count):
            times = {}
            for slot in range(len(policies)):
                if len(policies) == 2:
                    index = (block + slot) % 2
                else:
                    index = (block + slot * (-1 if block // len(policies) % 2 else 1)) % len(policies)
                policy = policies[index]
                row = samples[cursor]
                cursor += 1
                require((int(row["order"]), row["shape"], int(row["pair"]), row["policy"], row["workers"])
                        == (cursor, name, block + 1, policy, str(len(worker_cpus))),
                        f"{directory}: unexpected ordering or unmatched row {cursor}")
                require(tuple(int(row[key]) for key in ("tasks", "edges", "regions")) == signature(name, config),
                        f"{directory}: wrong graph signature at row {cursor}")
                seconds = float(row["elapsed_seconds"])
                require(math.isfinite(seconds) and seconds > 0 and
                        math.isclose(float(row["tasks_per_second"]), int(row["tasks"]) / seconds, rel_tol=1e-14),
                        f"{directory}: invalid timing or throughput at row {cursor}")
                checksum = row["checksum"]
                require(checksum.isascii() and checksum.isdecimal() and int(checksum) < 2**64,
                        f"{directory}: checksum must be exact uint64 at row {cursor}")
                checksums.add(int(checksum))
                times[policy] = seconds
            blocks.append(times)
        require(len(checksums) == 1, f"{directory}: checksum differs within {name}")
        result[name] = (checksums.pop(), blocks)
    return config, result, samples


def spread(values):
    center = median(values)
    return center, median(abs(value - center) for value in values)


def compare(blocks, base, policy):
    ratios = [block[base] / block[policy] for block in blocks]
    center, mad = spread(ratios)
    return center, mad, min(ratios), max(ratios), sum(r > 1 for r in ratios), sum(r < 1 for r in ratios)


def check_archived_pairs(directory, result, policies):
    pairs = rows(directory / "paired.csv",
                 ("shape", "baseline", "variant", "blocks", "median_speedup", "mad", "min", "max",
                  "variant_faster", "baseline_faster"))
    expected = {(shape, base, policy) for shape in result for base in policies[:3]
                for policy in policies if base != policy}
    found = {(r["shape"], r["baseline"], r["variant"]) for r in pairs}
    require(len(pairs) == len(expected) and found == expected,
            f"{directory}: paired summary has missing or duplicate rows")
    for row in pairs:
        _, blocks = result[row["shape"]]
        summary = compare(blocks, row["baseline"], row["variant"])
        source = tuple(float(row[key]) for key in ("median_speedup", "mad", "min", "max")) + (
            int(row["variant_faster"]), int(row["baseline_faster"]))
        require(int(row["blocks"]) == len(blocks) and
                all(math.isclose(a, b, rel_tol=1e-13, abs_tol=1e-15) for a, b in zip(summary, source)),
                f"{directory}: incorrect archived comparison {row}")


def require_inputs(parser, paths):
    missing = [str(path) for path in paths if not path.is_file()]
    if missing:
        parser.error("missing raw evidence or required inputs: " + ", ".join(missing[:5])
                     + (" (more files missing)" if len(missing) > 5 else ""))


def run_inputs(directory, *, paired=False, variants=True):
    names = ["run.csv", "placements.csv", "samples.csv"]
    if variants:
        names.append("variants.csv")
    if paired:
        names.append("paired.csv")
    return [directory / name for name in names]


def session_inputs(session):
    topology = session / "topology"
    machine = topology / "machine.json"
    return [session / "session.json", topology / "cpus.csv", topology / "caches.csv",
            machine if machine.is_file() else topology / "machine.csv",
            *(path for name in MATRIX for path in run_inputs(session / name))]


def contention_inputs(results):
    return [
        *(path for name in ("four-distinct-cores", "four-distinct-cores-repeat")
          for path in run_inputs(results / "locality" / name, variants=False)),
        *(path for name in CONTENTION_RUNS.values()
          for path in run_inputs(results / "contention" / name, paired=True)),
    ]


def audit(results):
    parent = results / "contention"
    r2 = results / "locality"
    r2_outputs = [read_run(r2 / name, POLICIES[:2], "four", "all", 12, "off", DEFAULTS)[1]
                  for name in ("four-distinct-cores", "four-distinct-cores-repeat")]
    counts = [0, 0, 0]
    diagnostic_checksums = {}
    print("| Archive | UTC start | Workload | Exact checksum | Baseline → variant | Median ± MAD | Variant wins |")
    print("| --- | --- | --- | ---: | --- | ---: | ---: |")
    for name, (plan, shape, count, steps, tracing) in R3_RUNS.items():
        directory = parent / CONTENTION_RUNS[name]
        config, result, samples = read_run(directory, POLICIES[:6], plan, shape, count, tracing,
                                           {**DEFAULTS, "steps": str(steps), "compiler": "GNU 14.2.0"})
        check_archived_pairs(directory, result, POLICIES[:6])
        counts[0] += len(samples)
        counts[1] += len(result) * 15
        counts[2] += len(POLICIES[:6]) * len(PLANS[plan].split(","))
        for workload, (checksum, blocks) in result.items():
            if steps == 8:
                require(diagnostic_checksums.setdefault(workload, checksum) == checksum,
                        f"{directory}: trace mode changed checksum")
            else:
                require(checksum == HISTORICAL[workload], f"{directory}: wrong historical checksum for {workload}")
                if workload in {"mixed", "adverse"}:
                    require(all(old[workload][0] == checksum for old in r2_outputs), "Round 2 output differs")
            comparisons = (
                ("fifo", "contention"), ("locality", "contention"), ("contention", "queue-only"),
                ("contention", "no-reuse"), ("contention", "sharing-only"), ("fifo", "locality"),
                ("fifo", "no-reuse"),
            )
            for base, policy in comparisons:
                center, mad, _, _, wins, _ = compare(blocks, base, policy)
                print(f"| {name} | {config['started_utc']} | {workload} | {checksum} | {base} → {policy} "
                      f"| {center:.3f} ± {mad:.3f} | {wins}/{count} |")
    print(f"\nValidated {counts[0]} samples, {counts[1]} archived paired summaries, {counts[2]} pins, "
          "and matching Round 2 mixed/adverse outputs in both four-core runs.")


def read_primary(path, repeated):
    record = json.loads((path / "session.json").read_text(encoding="utf-8"))
    names = list(reversed(MATRIX)) if repeated else list(MATRIX)
    require(record["kind"] == "primary" and record["repeat"] == repeated and
            record["configuration_order"] == names and [i["label"] for i in record["invocations"]] == names,
            f"{path}: incomplete or reordered session")
    result = {}
    topology = path / "topology"
    machine_path = topology / "machine.json"
    if machine_path.is_file():
        machine = json.loads(machine_path.read_text(encoding="utf-8"))
    else:
        machine = {row["key"]: row["value"] for row in rows(topology / "machine.csv", ("key", "value"))}
    require(machine.get("host", "").casefold() == record["host"].casefold(), f"{path}: machine and session hosts differ")
    validate_plans(topology / "cpus.csv")
    start = datetime.fromisoformat(record["started_utc"])
    finish = datetime.fromisoformat(record["finished_utc"])
    latest = start.replace(microsecond=0)
    for name in names:
        shape, plan, overrides = MATRIX[name]
        parameters = {**DEFAULTS, "image_side": "1024", "band_rows": "8"}
        parameters.update({RUN_KEYS.get(key, key): str(value) for key, value in overrides.items()})
        config, workload, _ = read_run(path / name, POLICIES, plan, shape, 14, "off", parameters)
        timestamp = datetime.fromisoformat(config["started_utc"].replace("Z", "+00:00"))
        require(latest <= timestamp <= finish, f"{path}: run timestamps outside session ordering")
        latest = timestamp
        result[name] = (config, *workload[shape])
    return record, result


def cell(blocks, base, policy):
    center, mad, _, _, wins, _ = compare(blocks, base, policy)
    return f"{center:.2f}±{mad:.2f} ({wins})"


def primary(first, second, destination):
    a, ar = read_primary(first, False)
    b, br = read_primary(second, True)
    require(a["host"] == b["host"] and a["platform"] == b["platform"] and
            a["executable_sha256"] == b["executable_sha256"] and
            datetime.fromisoformat(b["started_utc"]) - datetime.fromisoformat(a["finished_utc"]) >= timedelta(minutes=10),
            "primary sessions require the same host/build and at least ten minutes of separation")
    for filename in ("cpus.csv", "caches.csv"):
        require(rows(first / "topology" / filename) == rows(second / "topology" / filename),
                f"topology changed between sessions: {filename}")
    summaries, comparisons = [], []
    variants = POLICIES[1:]
    print("| Configuration | FIFO median ms A / B | " + " | ".join(variants) + " |")
    print("| --- | ---: | " + " | ".join(["---:"] * len(variants)) + " |")
    for name in MATRIX:
        ac, checksum, aa = ar[name]
        bc, repeat_checksum, bb = br[name]
        require(checksum == repeat_checksum and
                {k: v for k, v in ac.items() if k != "started_utc"} ==
                {k: v for k, v in bc.items() if k != "started_utc"}, f"{name}: unmatched sessions")
        if name.startswith("dev-"):
            require(checksum == HISTORICAL[ac["shape"]], f"{name}: changed the development input or output")
        equivalent = {"large-four": "large-smt", "hintless-four": "mixed-four", "image-coarse-four": "image-coarse"}
        if name in equivalent:
            require(checksum == ar[equivalent[name]][1], f"{name}: mapping or hint control changed work")
        times = [median([block["fifo"] for block in session]) for session in (aa, bb)]
        print(f"| {name} | {times[0]*1e3:.3f} / {times[1]*1e3:.3f} | " +
              " | ".join(f"{cell(aa, 'fifo', p)} / {cell(bb, 'fifo', p)}" for p in variants) + " |")
        tasks = signature(ac["shape"], ac)[0]
        for label, session in (("A", aa), ("B", bb)):
            for policy in POLICIES:
                values = [block[policy] for block in session]
                center, mad = spread(values)
                delta = median([block[policy] - block["fifo"] for block in session]) * 1e9 / tasks
                summaries.append((name, label, policy, tasks, checksum, center, mad, tasks / center, delta))
        for base, policy in combinations(POLICIES, 2):
            acmp, bcmp = compare(aa, base, policy), compare(bb, base, policy)
            agreement = ("variant" if all(x[0] >= 1.05 and x[4] >= 11 for x in (acmp, bcmp)) else
                         "baseline" if all(x[0] <= 1 / 1.05 and x[5] >= 11 for x in (acmp, bcmp)) else "mixed")
            comparisons.append((name, base, policy, *acmp, *bcmp, abs(acmp[0] - bcmp[0]), agreement))
    if destination:
        destination.mkdir(parents=True)
        write_csv(destination / "elapsed.csv", "config,session,policy,tasks,checksum,median_s,mad_s,tasks_per_s,median_delta_from_fifo_ns_per_task", summaries)
        metrics = ("median", "mad", "min", "max", "variant_wins", "baseline_wins")
        paired = ",".join(f"{label}_{metric}" for label in ("a", "b") for metric in metrics)
        write_csv(destination / "comparisons.csv", f"config,baseline,variant,{paired},between_session_median_range,agreement", comparisons)


def write_csv(path, header, data):
    with path.open("x", newline="", encoding="utf-8") as target:
        writer = csv.writer(target)
        writer.writerow(header.split(","))
        writer.writerows(data)


def main():
    sys.stdout.reconfigure(encoding="utf-8")
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--audit", action="store_true")
    parser.add_argument("--evidence-root", type=Path, help="external bundle containing benchmarks/results")
    parser.add_argument("--first", type=Path, help="raw session A directory")
    parser.add_argument("--second", type=Path, help="raw session B directory")
    parser.add_argument("--csv", type=Path, help="write machine-readable generated comparison tables")
    args = parser.parse_args()
    evidence = args.evidence_root.resolve() if args.evidence_root else None
    if args.audit:
        if not evidence:
            parser.error("--audit requires --evidence-root with the historical raw results")
        results = evidence / "benchmarks/results"
        require_inputs(parser, contention_inputs(results))
        audit(results)
        return

    first, second = args.first, args.second
    if not first and not second and evidence:
        first = evidence / "benchmarks/results/policy-comparison/session-a"
        second = evidence / "benchmarks/results/policy-comparison/session-b"
    if not first or not second:
        parser.error("supply --evidence-root or both --first and --second with raw session directories")
    if args.csv:
        target = args.csv.resolve()
        protected = (ROOT, first.resolve(), second.resolve(), *((evidence,) if evidence else ()))
        if target.exists() or any(target.is_relative_to(path) for path in protected):
            parser.error("--csv must be a new directory outside the checkout and evidence inputs")
    require_inputs(parser, session_inputs(first) + session_inputs(second))
    primary(first, second, args.csv)


if __name__ == "__main__":
    main()
