"""Independently validate Round 6 raw evidence and reproduce the comparison tables."""
import argparse
from collections import Counter, defaultdict
import csv
from datetime import datetime
from decimal import Decimal, ROUND_CEILING, getcontext
import hashlib
import json
from pathlib import Path
from statistics import median

ROOT = Path(__file__).resolve().parent
CHECKOUT = ROOT.parents[1] if ROOT.parent.name == "experiments" else ROOT
# The archived sessions bind the original runner to their historical executable.
FROZEN_RUNNER_SHA256 = "0c321c8acac0ece8a0e7baea4e3c5388dcce791900ea27e2617d180db515dfe3"
FROZEN_EXECUTABLE_SHA256 = "e1c150772381d0096214f9bcf826b440cb8ea0989b3c3a3187253e54db83c391"
KEYS = ("tasks", "edges", "graph_hash", "input_hash", "output_hash")
MASK = (1 << 64) - 1
OFF = 0xcbf29ce484222325
getcontext().prec = 42


def require(condition, message):
    if not condition:
        raise ValueError(message)


def rows(path):
    with path.open(encoding="utf-8", newline="") as source:
        reader = csv.DictReader(source)
        result = list(reader)
    require(result and all(None not in row and all(value is not None for value in row.values()) for row in result),
            f"{path}: empty or malformed CSV")
    return result


def number(value, context):
    require(value.isascii() and value.isdecimal(), f"{context}: expected exact nonnegative integer, got {value!r}")
    return int(value)


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def identify(path):
    identity, = rows(path / "identity.csv")
    integers = {name: number(identity[name], path) for name in (*KEYS, "construction_ns", "gate_root", "gate_end")}
    require(identity["build_type"] == "Release" and identity["compiler"] == "GNU 14.2.0", f"{path}: wrong build")
    require(all(integers[name] <= MASK for name in KEYS), f"{path}: unsigned value out of range")
    return integers


def graph(path, identity):
    tasks = rows(path / "graph.csv")
    size = identity["tasks"]
    require(len(tasks) == size, f"{path}: bad graph size")
    edges = []
    costs = []
    value = ((OFF ^ size) * 0x100000001b3) & MASK
    for i, row in enumerate(tasks):
        require(number(row["task"], path) == i, f"{path}: bad graph task ID")
        children = [number(child, path) for child in row["successors"].split()]
        require(len(set(children)) == len(children) and all(i < child < size for child in children),
                f"{path}: invalid benchmark graph")
        cost = number(row["supplied_cost"], path)
        require(cost > 0, f"{path}: zero supplied estimate")
        edges.append(children)
        costs.append(cost)
        for entry in [len(children), *children]:
            value = ((value ^ entry) * 0x100000001b3) & MASK
    require(value == identity["graph_hash"] and sum(map(len, edges)) == identity["edges"], f"{path}: graph digest differs")
    return edges, costs


def placement(path, plan, calibration):
    data = rows(path / "placements.csv")
    pools = ["fifo"] if calibration else ["fifo", "critical-path"]
    expected = [(pool, i, cpu, "pinned", cpu) for pool in pools for i, cpu in enumerate(plan)]
    observed = [(row["pool"], number(row["worker"], path), number(row["requested_cpu"], path),
                 row["status"], number(row["observed_cpu"], path)) for row in data]
    require(observed == expected, f"{path}: worker placement differs from protocol")
    return {pool: number(next(row["startup_ns"] for row in data if row["pool"] == pool), path) for pool in pools}


def same_identity(found, expected, path):
    require(all(found[key] == expected[key] for key in KEYS), f"{path}: graph, input or output changed")


def check_calibration(path, plan, repetitions, cost_hash):
    identity = identify(path)
    edges, supplied = graph(path, identity)
    placement(path, plan, True)
    raw = rows(path / "calibration.csv")
    count = identity["tasks"]
    require(len(raw) == count * repetitions, f"{path}: incomplete calibration")
    tasks = [[] for _ in range(count)]
    for line, row in enumerate(raw):
        rep, task = divmod(line, count)
        worker = number(row["worker"], path)
        require(number(row["repetition"], path) == rep and number(row["task"], path) == task and
                worker < len(plan) and int(row["start_cpu"]) == int(row["end_cpu"]) == plan[worker],
                f"{path}: calibration identity or affinity differs on row {line + 1}")
        tasks[task].append(number(row["duration_ns"], path))
    frozen = path / "costs.txt"
    costs = [number(x, path) for x in frozen.read_text(encoding="ascii").splitlines()]
    require(costs == [max(100, median(values)) for values in tasks] and digest(frozen) == cost_hash,
            f"{path}: frozen costs fail raw median audit")
    return identity, (edges, supplied), number((path / "calibration-wall-ns.txt").read_text(encoding="ascii").strip(), path)


def permutation(labels, index):
    width = len(labels)
    rotation = index % width
    direction = -1 if (index // width) % 2 else 1
    return [labels[(rotation + direction * slot) % width] for slot in range(width)]


def check_samples(path, baseline, structure, plan, policies, blocks, diagnostic=False):
    identity = identify(path)
    same_identity(identity, baseline, path)
    require(graph(path, identity) == structure, f"{path}: graph edges or supplied estimates changed")
    startups = placement(path, plan, False)
    samples = rows(path / "samples.csv")
    multiplicity = 2 if diagnostic else 1
    require(len(samples) == blocks * len(policies) * multiplicity, f"{path}: unmatched sample count")
    by_policy = defaultdict(list)
    for index, row in enumerate(samples):
        block, offset = divmod(index, len(policies) * multiplicity)
        slot, step = divmod(offset, multiplicity)
        expected_policy = permutation(policies, block)[slot]
        traced = diagnostic and (block + step) % 2 == 1
        require((row["block"], row["slot"], row["policy"], row["trace"]) ==
                (str(block + 1), str(slot + 1), expected_policy, str(int(traced))),
                f"{path}: block, policy, slot or trace-order mismatch at row {index + 1}")
        for key in ("graph_hash", "input_hash", "output_hash", "construction_ns"):
            require(number(row[key], path) == identity[key], f"{path}: sample {key} changed")
        pool = "fifo" if expected_policy == "fifo" else "critical-path"
        require(number(row["pool_ns"], path) == startups[pool], f"{path}: pool-startup reference differs")
        prep, elapsed, first, verification = (Decimal(number(row[key], path)) for key in
                                              ("prep_ns", "elapsed_ns", "first_ns", "verify_ns"))
        require(elapsed > 0 and first == prep + elapsed and (expected_policy != "fifo" or prep == 0),
                f"{path}: timing or first-use calculation is invalid")
        by_policy[(expected_policy, traced)].append((elapsed, prep, first, verification))
    return identity, by_policy


def spread(values):
    center = median(values)
    return center, median(abs(value - center) for value in values)


def paired(reference, candidate):
    ratios = [x / y for x, y in zip(reference, candidate, strict=True)]
    reverse = [y / x for x, y in zip(reference, candidate, strict=True)]
    value, mad = spread(ratios)
    inverted, inverted_mad = spread(reverse)
    elapsed_ref, elapsed_ref_mad = spread(reference)
    elapsed_cand, elapsed_cand_mad = spread(candidate)
    return {
        "speedup": value, "ratio_mad": mad, "wins": sum(x > 1 for x in ratios),
        "reverse_speedup": inverted, "reverse_mad": inverted_mad, "reverse_wins": sum(x > 1 for x in reverse),
        "baseline_ns": elapsed_ref, "baseline_mad_ns": elapsed_ref_mad,
        "candidate_ns": elapsed_cand, "candidate_mad_ns": elapsed_cand_mad,
        "saved_ns": median(x - y for x, y in zip(reference, candidate, strict=True)),
    }


def classify(data, blocks):
    threshold = (3 * blocks + 3) // 4
    if all(row["speedup"] >= Decimal("1.05") and row["wins"] >= threshold for row in data):
        return "candidate"
    if all(row["reverse_speedup"] >= Decimal("1.05") and row["reverse_wins"] >= threshold for row in data):
        return "baseline"
    return "mixed"


def save_csv(path, records):
    with path.open("w", newline="", encoding="utf-8") as target:
        writer = csv.DictWriter(target, list(records[0]))
        writer.writeheader()
        writer.writerows(records)


def preparation(label, session, preparation_policy, values, fifo, identity, calibration_wall, startup):
    execution, prep, first, verify = map(list, zip(*values))
    preparation_time, prep_mad = spread(prep)
    saving = median(a[0] - b[0] for a, b in zip(fifo, values, strict=True))
    breakeven = max(1, int((preparation_time / saving).to_integral_value(rounding=ROUND_CEILING))) if saving > 0 else ""
    return {"case": label, "session": session, "policy": preparation_policy,
            "graph_construction_ns": identity["construction_ns"], "pool_startup_ns": startup,
            "preparation_median_ns": preparation_time, "preparation_mad_ns": prep_mad,
            "run_median_ns": median(execution), "verification_median_ns": median(verify),
            "first_use_median_ns": median(first),
            "amortized_10_median_ns": median(t + p / 10 for t, p in zip(execution, prep, strict=True)),
            "amortized_100_median_ns": median(t + p / 100 for t, p in zip(execution, prep, strict=True)),
            "calibration_wall_ns": calibration_wall if preparation_policy == "measured" else 0,
            "first_with_calibration_ns": median(first) + (calibration_wall if preparation_policy == "measured" else 0),
            "median_paired_execution_saved_ns": saving,
            "estimated_break_even_runs": breakeven if preparation_policy != "fifo" else ""}


def validate_stage(result, matrix, protocol, name, expected_cases):
    path = result / name
    meta = json.loads((path / "session.json").read_text(encoding="utf-8"))
    require(meta["stage"] == name and meta["complete"] and meta["cases"] == expected_cases and
            meta["finished_cases"] == expected_cases, f"{path}: incomplete or reordered session")
    require(datetime.fromisoformat(meta["started_utc"]) <= datetime.fromisoformat(meta["finished_utc"]),
            f"{path}: invalid stage times")
    for key, artifact in {"matrix_sha256": ROOT / "matrix.json", "protocol_sha256": protocol}.items():
        require(meta["frozen"][key] == digest(artifact), f"{path}: {key} mismatch")
    frozen = meta["frozen"]
    recorded = frozen["runner_sha256"]
    current = digest(Path(__file__).with_name("run.py"))
    historical = (frozen["executable_sha256"], recorded) == (FROZEN_EXECUTABLE_SHA256, FROZEN_RUNNER_SHA256)
    require(recorded == current or historical, f"{path}: runner_sha256 mismatch")
    cpus = {int(row["cpu"]): row for row in rows(path / "topology/cpus.csv")}
    for label, plan in matrix["plans"].items():
        groups = Counter()
        for cpu in plan:
            row = cpus[cpu]
            require(row["allowed"] == "yes" and row["core_class"] == "windows_efficiency_class_1",
                    f"{path}: CPU in {label} became unavailable or changed class")
            groups[row["package"], row["core"]] += 1
        require(set(groups.values()) == {2 if label.endswith("-smt") else 1}, f"{path}: {label} relationship differs")
    return meta


def diagnostic_rows(result, cal, case, plan, matrix):
    label = case[0]
    path = result / "diagnostics" / label
    policies = matrix["policies"][:3]
    count = matrix["diagnostic_blocks"]
    reference, structure, _ = cal
    identity, timing = check_samples(path, reference, structure, plan, policies, count, True)
    edges, supplied = structure
    by_run = defaultdict(list)
    for row in rows(path / "trace.csv"):
        key = (number(row["block"], path), row["policy"])
        by_run[key].append({field: int(value) for field, value in row.items() if field != "policy"})
    require(set(by_run) == {(block, mode) for block in range(1, count + 1) for mode in policies},
            f"{path}: incomplete traces")
    records = []
    for mode in policies:
        starts, ends, claims, decisions = [], [], [], []
        ranks = [0] * len(edges)
        costs = [0] * len(edges) if mode == "fifo" else [1] * len(edges) if mode == "unit" else supplied
        if mode != "fifo":
            for v in reversed(range(len(edges))):
                ranks[v] = costs[v] + max((ranks[u] for u in edges[v]), default=0)
        for block in range(1, count + 1):
            trace = by_run[block, mode]
            require([row["task"] for row in trace] == list(range(len(edges))) and
                    sorted(row["admission"] for row in trace) == list(range(1, len(edges) + 1)) and
                    sorted(row["dispatch"] for row in trace) == list(range(1, len(edges) + 1)),
                    f"{path}: trace admissions or dispatches were incomplete")
            for i, row in enumerate(trace):
                cpu = plan[row["worker"]]
                require(row["rank"] == ranks[i] and row["cost"] == costs[i] and
                        row["start_cpu"] == row["end_cpu"] == cpu and row["ready_set"] >= 1 and
                        0 <= row["ready_ns"] <= row["claim_ns"] <= row["start_ns"] <= row["end_ns"] and
                        row["decision_ns"] >= 0, f"{path}: rank, worker placement, or trace time differs")
                require(all(row["end_ns"] <= trace[child]["ready_ns"] for child in edges[i]), f"{path}: premature successor")
                decisions.append(row["decision_ns"])
            if identity["gate_end"] != MASK:
                starts.append(trace[identity["gate_root"]]["start_ns"])
                ends.append(trace[identity["gate_end"]]["end_ns"])
                claims.append(trace[identity["gate_root"]]["dispatch"])
        off = [values[0] for values in timing[(mode, False)]]
        on = [values[0] for values in timing[(mode, True)]]
        records.append({"case": label, "policy": mode, "untraced_ns": median(off), "traced_ns": median(on),
                        "trace_slowdown": median(b / a for a, b in zip(off, on, strict=True)),
                        "decision_ns": median(decisions), "gate_root_dispatch": median(claims) if claims else "",
                        "gate_start_ns": median(starts) if starts else "", "gate_end_ns": median(ends) if ends else ""})
    return records


def check_inputs(parser, results, protocol, matrix, verify_a):
    cases = [case[0] for case in matrix["cases"]]
    stages = {"calibration": cases, "session-a": cases}
    if not verify_a:
        stages.update({"session-b": cases, "diagnostics": matrix["diagnostics"]})
    paths = [protocol]
    for stage, labels in stages.items():
        directory = results / stage
        paths.extend(directory / name for name in ("session.json", "topology/cpus.csv"))
        names = ["identity.csv", "graph.csv", "placements.csv"]
        if stage == "calibration":
            names.extend(("calibration.csv", "costs.txt", "calibration-wall-ns.txt"))
        else:
            names.append("samples.csv")
            if stage == "diagnostics":
                names.append("trace.csv")
        paths.extend(directory / label / name for label in labels for name in names)
    missing = [str(path) for path in paths if not path.is_file()]
    if missing:
        parser.error("missing raw experimental evidence: " + ", ".join(missing[:5])
                     + (" (more files missing)" if len(missing) > 5 else ""))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    inputs = parser.add_mutually_exclusive_group(required=True)
    inputs.add_argument("--evidence-root", type=Path, help="external bundle with experiments/critical-path/evidence")
    inputs.add_argument("--results", type=Path, help="raw stages collected by this edition's run.py")
    parser.add_argument("--out", type=Path, help="new analysis directory outside the source")
    parser.add_argument("--verify-a", action="store_true", help="check calibration and A without writing analysis")
    args = parser.parse_args()
    protected = [CHECKOUT]
    if args.evidence_root:
        bundle = args.evidence_root.resolve()
        protected.append(bundle)
        evidence = bundle / "experiments/critical-path/evidence"
        result, protocol = evidence / "results", evidence / "PROTOCOL.md"
    else:
        result, protocol = args.results.resolve(), ROOT / "README.md"
    protected.append(result)
    if not args.verify_a:
        target = args.out.resolve() if args.out else None
        if target is None or target.exists() or any(target.is_relative_to(path) for path in protected):
            parser.error("--out must be a new directory outside the checkout and evidence inputs")
    matrix = json.loads((ROOT / "matrix.json").read_text(encoding="utf-8"))
    check_inputs(parser, result, protocol, matrix, args.verify_a)
    cases = matrix["cases"]
    labels = [case[0] for case in cases]
    policies = matrix["policies"]
    blocks = matrix["blocks"]
    cal_meta = validate_stage(result, matrix, protocol, "calibration", labels)
    a_meta = validate_stage(result, matrix, protocol, "session-a", labels)
    require(cal_meta["frozen"] == a_meta["frozen"], "calibration and A differ in frozen inputs")
    sessions = ["session-a"]
    b_meta = None
    if not args.verify_a:
        b_meta = validate_stage(result, matrix, protocol, "session-b", labels[::-1])
        diagnostic = validate_stage(result, matrix, protocol, "diagnostics", [label for label in labels if label in matrix["diagnostics"]])
        gap = (datetime.fromisoformat(b_meta["started_utc"]) - datetime.fromisoformat(a_meta["finished_utc"])).total_seconds()
        require(gap >= matrix["minimum_gap_seconds"] and a_meta["frozen"] == b_meta["frozen"] == diagnostic["frozen"],
                "session gap or frozen inputs failed")
        sessions.append("session-b")
    comparisons, preparation_rows, sensitivity, diagnostics, table = [], [], [], [], []
    rankings = defaultdict(list)
    for case in cases:
        label, split, _, plan_name, *_ = case
        plan = matrix["plans"][plan_name]
        cal = check_calibration(result / "calibration" / label, plan, matrix["calibration_repetitions"], cal_meta["cost_hashes"][label])
        expected, structure, wall = cal
        if label in matrix["legacy_checksums"]:
            require(str(expected["output_hash"]) == matrix["legacy_checksums"][label], f"{label}: legacy checksum differs")
        scored = {}
        for session in sessions:
            path = result / session / label
            identity, samples = check_samples(path, expected, structure, plan, policies, blocks)
            scored[session] = {policy: samples[(policy, False)] for policy in policies}
            startup = placement(path, plan, False)
            for policy in policies:
                preparation_rows.append(preparation(label, session, policy, scored[session][policy], scored[session]["fifo"],
                                                    identity, wall, startup["fifo" if policy == "fifo" else "critical-path"]))
        if args.verify_a:
            continue
        for policy in policies[1:]:
            measures = {}
            for boundary, index in (("execution", 0), ("first-use", 2)):
                stats = [paired([row[index] for row in scored[session]["fifo"]],
                                [row[index] for row in scored[session][policy]]) for session in sessions]
                classification = classify(stats, blocks)
                measures[boundary] = (stats, classification)
                for session, row in zip(sessions, stats, strict=True):
                    comparisons.append({"case": label, "split": split, "plan": plan_name, "mode": policy,
                                        "boundary": boundary, "session": session, "classification": classification, **row})
                if boundary == "execution" and classification != "mixed":
                    key = "speedup" if classification == "candidate" else "reverse_speedup"
                    rankings[classification].append((min(row[key] for row in stats), label, policy, stats))
            stats, status = measures["execution"]
            first_stats, first_status = measures["first-use"]
            table.append(f"| {label} | {split} | {policy} | {stats[0]['speedup']:.3f} | {stats[1]['speedup']:.3f} | "
                         f"{status} | {first_stats[0]['speedup']:.3f} | {first_stats[1]['speedup']:.3f} | {first_status} |")
            if policy in ("measured", "perturbed", "misleading"):
                direct = [paired([r[0] for r in scored[session]["supplied"]],
                                 [r[0] for r in scored[session][policy]]) for session in sessions]
                direction = classify(direct, blocks)
                for session, row, relative_fifo in zip(sessions, direct, stats, strict=True):
                    sensitivity.append({"case": label, "split": split, "mode": policy, "session": session,
                                        "relative_to_supplied": direction, "relative_to_fifo": status,
                                        "fifo_over_candidate": relative_fifo["speedup"], **row})
        if label in matrix["diagnostics"]:
            diagnostics.extend(diagnostic_rows(result, cal, case, plan, matrix))
    if args.verify_a:
        print(f"Verified calibration and session A for {len(cases)} configurations.")
        return

    args.out.mkdir(parents=True, exist_ok=False)
    save_csv(args.out / "comparisons.csv", comparisons)
    save_csv(args.out / "preparation-costs.csv", preparation_rows)
    save_csv(args.out / "cost-sensitivity.csv", sensitivity)
    save_csv(args.out / "trace-overhead.csv", diagnostics)
    summary = ["# Round 6 independent analysis", "",
               f"Verified {len(cases) * len(policies) * blocks * 2:,} raw timed samples in "
               f"{len(cases) * blocks * 2} complete matched blocks, {len(cases)} configurations and two sessions. "
               f"Session B started {gap:.3f} seconds after A finished. Both sessions used the same executable and "
               "frozen inputs. Exact checksums, placements, calibration medians and first-use arithmetic passed.", "",
               "Per-session ratios below are FIFO divided by candidate. The direction columns apply the prespecified "
               "1.05 and 9-of-12 rule independently in both sessions. Candidate and baseline indicate the repeatable winner.", ""]
    for key, title in (("candidate", "Strongest repeatable execution benefit"), ("baseline", "Largest repeatable execution regression")):
        if not rankings[key]:
            summary.extend([f"**{title}** was absent.", ""])
            continue
        _, label, policy, data = max(rankings[key], key=lambda value: value[0])
        field = "speedup" if key == "candidate" else "reverse_speedup"
        wins = "wins" if key == "candidate" else "reverse_wins"
        summary.extend([f"**{title}** was {policy} on {label}. Session medians were {data[0][field]:.3f}× and "
                        f"{data[1][field]:.3f}× in the winning direction, with {data[0][wins]}/12 and "
                        f"{data[1][wins]}/12 wins.", ""])
    summary.extend(["| Case | Split | Mode | A execution | B execution | Execution direction | A first-use | B first-use | First-use direction |",
                    "| --- | --- | --- | ---: | ---: | --- | ---: | ---: | --- |", *table, "",
                    "[Paired statistics](comparisons.csv), [Preparation and reuse](preparation-costs.csv), "
                    "[Cost sensitivity vs supplied](cost-sensitivity.csv), [Trace diagnostics](trace-overhead.csv)"])
    (args.out / "SUMMARY.md").write_text("\n".join(summary) + "\n", encoding="utf-8")
    print(summary[2])
    print("\n".join(line for line in summary if line.startswith("**")))


if __name__ == "__main__":
    main()
