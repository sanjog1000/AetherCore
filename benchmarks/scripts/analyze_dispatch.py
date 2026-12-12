"""Analyze Round 4 archived dispatch traces, placements, and tracing overhead."""

import argparse
from collections import defaultdict
from pathlib import Path
from itertools import groupby
from statistics import median

from analyze_policies import DEFAULTS, RUN_KEYS, read_run, require, require_inputs, rows, run_inputs, spread
from run_policy_matrix import DIAGNOSTICS, MATRIX, PLANS, POLICIES

DEVELOPMENT = ("dev-compute", "dev-adverse", "dev-smt", "dev-four")
TRACE_FIELDS = ("order", "shape", "policy", "task", "assigned_worker", "executing_worker", "requested_cpu",
                "start_cpu", "end_cpu", "ready_ns", "assigned_ns", "claim_ns", "start_ns", "end_ns",
                "queue_wait_ns", "execution_ns", "decision_ns", "queue_offset", "pressure_penalty",
                "queue_penalty", "score", "task_pressure", "work_units", "succeeded", "threw", "reason",
                "ready_order", "dispatch_order", "completion_order", "bypassed")


def valid_trace(directory, samples, mapping):
    table = rows(directory / "trace.csv", TRACE_FIELDS)
    order_groups = [(int(order), list(group)) for order, group in groupby(table, lambda r: r["order"])]
    require([order for order, _ in order_groups] == list(range(1, len(samples) + 1)),
            f"{directory}: unexpected traced sample order")
    by_policy = defaultdict(dict)
    for (_, tasks), sample in zip(order_groups, samples):
        count = int(sample["tasks"])
        require([int(r["task"]) for r in tasks] == list(range(count)), f"{directory}: incomplete task traces")
        for sequence in ("ready_order", "dispatch_order", "completion_order"):
            require(sorted(int(r[sequence]) for r in tasks) == list(range(1, count + 1)),
                    f"{directory}: invalid {sequence}")
        for row in tasks:
            worker = int(row["assigned_worker"])
            cpu = mapping[worker]
            stamps = [int(row[k]) for k in ("ready_ns", "assigned_ns", "claim_ns", "start_ns", "end_ns")]
            valid = (row["shape"] == sample["shape"] and row["policy"] == sample["policy"] and
                     row["executing_worker"] == str(worker) and
                     row["requested_cpu"] == row["start_cpu"] == row["end_cpu"] == cpu and
                     row["succeeded"] == "1" and row["threw"] == "0" and
                     stamps == sorted(stamps) and stamps[0] >= 0 and
                     int(row["queue_wait_ns"]) == stamps[3] - stamps[0] and
                     int(row["execution_ns"]) == stamps[4] - stamps[3] and int(row["decision_ns"]) >= 0)
            require(valid, f"{directory}: inconsistent task trace {row['order']}/{row['task']}")
        by_policy[sample["policy"]][int(sample["pair"])] = tasks
    return by_policy


def overlaps(runs, cores, paired_pressure):
    same_smt = same_class = 0
    for tasks in runs.values():
        active = []
        if paired_pressure:
            # Only the two long memory readers per stage. The join is short.
            tasks = [r for r in tasks if int(r["task"]) % 3 < 2]
        for row in sorted(tasks, key=lambda r: int(r["start_ns"])):
            start = int(row["start_ns"])
            active = [peer for peer in active if int(peer["end_ns"]) > start]
            if int(row["end_ns"]) <= start:
                continue
            for peer in active:
                cpu, other = row["start_cpu"], peer["start_cpu"]
                if cpu != other and cores[cpu] == cores[other]:
                    same_smt += 1
                    same_class += (row["task_pressure"] == peer["task_pressure"] and
                                   row["task_pressure"] != "unknown")
            active.append(row)
    return same_smt, same_class


def metrics(directory, name, on, off, samples, plan, policies, label, adverse_roles):
    worker_cpus = PLANS[plan].split(",")
    cpu_rows = rows(directory / "cpus.csv", ("cpu", "package", "core"))
    cores = {r["cpu"]: (r["package"], r["core"]) for r in cpu_rows}
    per_policy = valid_trace(directory, samples, worker_cpus)
    for policy in policies:
        runs = per_policy[policy]
        tasks = [r for group in runs.values() for r in group]
        total = len(tasks)
        worker_changes, choice_changes = [], []
        for baseline in ("fifo", "queue-only", "no-reuse", "contention"):
            pairs = [(r, q) for block, group in runs.items()
                     for r, q in zip(group, per_policy[baseline][block])]
            worker_changes.append(sum(r["assigned_worker"] != q["assigned_worker"] for r, q in pairs) / total)
            choice_changes.append(sum((r["assigned_worker"], r["dispatch_order"]) !=
                                      (q["assigned_worker"], q["dispatch_order"]) for r, q in pairs) / total)
        older = sum(int(r["queue_offset"]) != 0 for r in tasks)
        median_ns = [median(int(r[key]) for r in tasks) for key in ("queue_wait_ns", "execution_ns", "decision_ns")]
        selected_ns = median(int(r["assigned_ns"]) - int(r["ready_ns"]) for r in tasks)
        total_decision = sum(int(r["decision_ns"]) for r in tasks) / len(runs) / 1e3
        scored = sum(r["reason"] == "contention_scored" for r in tasks)
        reuse = sum(int(r["score"]) != 0 for r in tasks)
        pressure = sum(int(r["pressure_penalty"]) != 0 for r in tasks)
        queue = sum(int(r["queue_penalty"]) != 0 for r in tasks)
        all_overlap, class_overlap = overlaps(runs, cores, samples[0]["shape"] == "pressure")
        trace_ratio = ""
        if off is not None:
            center, mad = spread([a[policy] / b[policy] for a, b in zip(on, off)])
            trace_ratio = f"{center:.3f} +/- {mad:.3f}"
        print(f"| {label} | {name} | {policy} | {total} | {selected_ns:.0f} | {median_ns[0]:.0f} "
              f"| {median_ns[1]:.0f} | {median_ns[2]:.0f} | {total_decision:.1f} | {scored} "
              f"| {older} | {reuse}/{pressure}/{queue} | {all_overlap}/{class_overlap} "
              f"| {'/'.join(f'{100 * d:.1f}' for d in worker_changes)} "
              f"| {'/'.join(f'{100 * d:.1f}' for d in choice_changes)} | {trace_ratio} |")
        if name in {"dev-adverse", "adverse-wide"}:
            width, cold_count = (5, 1) if name == "dev-adverse" else (10, 2)
            cold = [r for r in tasks if 1 <= int(r["task"]) % width <= cold_count]
            hot = [r for r in tasks if int(r["task"]) % width > cold_count]
            ages = [median(int(r["start_ns"]) - int(r["ready_ns"]) for r in role) for role in (cold, hot)]
            skipped = sum(int(r["bypassed"]) != 0 for r in cold)
            adverse_roles.append((label, name, policy, len(cold), *ages, skipped))


def dispatch_inputs(before, after, sibling):
    return [
        *(path for directory, names in ((before, DEVELOPMENT), (after, DIAGNOSTICS))
          for name in names for path in
          [*run_inputs(directory / f"{name}-on"), directory / f"{name}-on/trace.csv",
           directory / f"{name}-on/cpus.csv"]),
        *(path for directory, names in ((before, DEVELOPMENT[:2]), (after, DIAGNOSTICS))
          for name in names for path in run_inputs(directory / f"{name}-off")),
        *run_inputs(sibling), sibling / "trace.csv", sibling / "cpus.csv",
    ]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--evidence-root", type=Path, required=True, help="external bundle with the historical contention trace")
    parser.add_argument("--before", type=Path, help="override the pre-refinement traces directory")
    parser.add_argument("--after", type=Path, help="override the post-refinement traces directory")
    args = parser.parse_args()
    results = args.evidence_root / "benchmarks/results"
    base = results / "policy-comparison"
    before = args.before or base / "pre-refinement-traces"
    after = args.after or base / "post-refinement-traces"
    sibling = results / "contention/smt-all-traced"
    require_inputs(parser, dispatch_inputs(before, after, sibling))
    print("| Archive | Config | Policy | Tasks | Ready to assignment ns | Ready to body ns | Body ns "
          "| Decision ns | Mean run decision sum us | Scored choices | Bypasses | Reuse/pressure/queue applied "
          "| SMT overlaps / same pressure | Worker differs vs FIFO/queue-only/no-reuse/full (%) "
          "| Worker or rank differs vs those policies (%) | Trace on/off |")
    print("| --- | --- | --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |")
    adverse_roles = []
    for archive, label, names, policies, count in (
        (before, "diagnosis-before", DEVELOPMENT, POLICIES[:6], 3),
        (after, "diagnosis-after", DIAGNOSTICS, POLICIES, 2),
    ):
        for name in names:
            shape, plan, overrides = MATRIX[name]
            parameters = DEFAULTS.copy()
            if len(policies) == 7:
                parameters.update({"image_side": "1024", "band_rows": "8"})
            parameters.update({RUN_KEYS.get(key, key): str(value) for key, value in overrides.items()})
            directory = archive / f"{name}-on"
            config, result, samples = read_run(directory, policies, plan, shape, count, "on", parameters)
            checksum, on = result[shape]
            off = None
            if len(policies) == 7 or name in DEVELOPMENT[:2]:
                untraced, off_result, _ = read_run(archive / f"{name}-off", policies, plan, shape, count,
                                                   "off", parameters)
                ignore = {"tracing", "started_utc"}
                require({k: v for k, v in config.items() if k not in ignore} ==
                        {k: v for k, v in untraced.items() if k not in ignore} and checksum == off_result[shape][0],
                        f"{directory}: trace on/off configuration or checksum changed")
                off = off_result[shape][1]
            metrics(directory, name, on, off, samples, plan, policies, label, adverse_roles)

    print("\n| Archive | Adverse graph | Policy | Cold gates | Median cold ready to body ns "
          "| Median hot ready to body ns | Cold gates bypassed at least once |")
    print("| --- | --- | --- | ---: | ---: | ---: | ---: |")
    for label, name, policy, count, cold_ns, hot_ns, skipped in adverse_roles:
        print(f"| {label} | {name} | {policy} | {count} | {cold_ns:.0f} | {hot_ns:.0f} | {skipped} |")

    # The historical placement claim used the eight-stage Round 3 diagnostic.
    directory = sibling
    _, _, samples = read_run(directory, POLICIES[:6], "smt-a", "all", 4, "on",
                                    {**DEFAULTS, "steps": "8"})
    pressure_rows = [r for r in samples if r["shape"] == "pressure"]
    # Validate the historical pressure rows against their recorded samples.
    trace = rows(directory / "trace.csv", TRACE_FIELDS)
    trace_by_order = {int(order): list(group) for order, group in groupby(trace, lambda r: r["order"])}
    cores = {r["cpu"]: (r["package"], r["core"]) for r in rows(directory / "cpus.csv")}
    mapping = PLANS["smt-a"].split(",")
    print("\nRound 3 sibling overlaps among long readers in 32 stages per variant")
    for policy in POLICIES[:6]:
        runs = {int(r["pair"]): trace_by_order[int(r["order"])] for r in pressure_rows if r["policy"] == policy}
        require(all(len(group) == 24 and all(r["start_cpu"] == r["end_cpu"] ==
                    mapping[int(r["assigned_worker"])] and r["shape"] == "pressure" and r["policy"] == policy
                    for r in group) for group in runs.values()), "unexpected Round 3 pressure trace")
        print(f"- {policy}: {overlaps(runs, cores, True)[0]}")


if __name__ == "__main__":
    main()
