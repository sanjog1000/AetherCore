"""Orchestrate the frozen serial Round 6 benchmark and preserve each attempt."""
import argparse
import csv
import ctypes
from datetime import datetime, timezone
import hashlib
import json
from pathlib import Path
import platform
import subprocess
import time

ROOT = Path(__file__).resolve().parent
MATRIX = ROOT / "matrix.json"
PROTOCOL = ROOT / "README.md"


def power():
    if platform.system() != "Windows":
        return {}
    scheme = subprocess.run(["powercfg", "/getactivescheme"], capture_output=True, text=True)
    # SYSTEM_POWER_STATUS starts with ACLineStatus, BatteryFlag and BatteryLifePercent.
    status = (ctypes.c_ubyte * 12)()
    ok = ctypes.windll.kernel32.GetSystemPowerStatus(ctypes.byref(status))
    return {
        "scheme": scheme.stdout.strip() if scheme.returncode == 0 else "unavailable",
        "ac_power": {0: "offline", 1: "online"}.get(status[0], "unknown") if ok else "unknown",
        "battery_percent": status[2] if ok and status[2] <= 100 else None,
    }


def now():
    return datetime.now(timezone.utc)


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def rows(path):
    with path.open(newline="", encoding="utf-8") as source:
        return list(csv.DictReader(source))


def save(path, data):
    temporary = path.with_suffix(".tmp")
    temporary.write_text(json.dumps(data, indent=2) + "\n", encoding="utf-8")
    temporary.replace(path)


def recorded(args, log):
    args = [str(value) for value in args]
    with log.open("x", encoding="utf-8") as output:
        output.write(subprocess.list2cmdline(args) + "\n")
        output.flush()
        subprocess.run(args, stdout=output, stderr=subprocess.STDOUT, check=True, cwd=ROOT)


def verify_topology(path, plans):
    cpus = {int(row["cpu"]): row for row in rows(path / "cpus.csv")}
    for name, ids in plans.items():
        selected = [cpus[cpu] for cpu in ids]
        if any(row["allowed"] != "yes" or not row["package"] or not row["core"] or
               row["core_class"] != "windows_efficiency_class_1" for row in selected):
            raise ValueError(f"{name} CPU affinity and core class must match the protocol")
        cores = [(row["package"], row["core"]) for row in selected]
        if name.endswith("-smt"):
            if len(set(cores)) != len(ids) // 2 or any(cores[i] != cores[i + 1] for i in range(0, len(ids), 2)):
                raise ValueError(f"{name} requires distinct adjacent sibling pairs")
        elif len(set(cores)) != len(ids):
            raise ValueError(f"{name} requires separate cores")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("stage", choices=["calibration", "session-a", "session-b", "diagnostics"])
    parser.add_argument("--build", type=Path, required=True)
    parser.add_argument("--results", type=Path, required=True, help="external directory for the staged campaign")
    parser.add_argument("--wait", action="store_true", help="wait out the minimum session B interval")
    args = parser.parse_args()
    matrix = json.loads(MATRIX.read_text(encoding="utf-8"))
    binary = (args.build / "aether-locality-bench.exe").resolve()
    topology = (args.build / "aether-bench.exe").resolve()
    results = args.results.resolve()
    stage = args.stage
    if results.is_relative_to(ROOT):
        parser.error("choose a result directory outside the experimental source")
    destination = results / stage
    frozen = {"executable_sha256": digest(binary), "topology_executable_sha256": digest(topology),
              "matrix_sha256": digest(MATRIX), "protocol_sha256": digest(PROTOCOL), "runner_sha256": digest(Path(__file__))}
    calibration = stage == "calibration"
    diagnostics = stage == "diagnostics"
    cases = matrix["cases"]
    if not calibration:
        reference = json.loads((results / "calibration/session.json").read_text(encoding="utf-8"))
        if not reference["complete"] or reference["frozen"] != frozen:
            raise ValueError("calibration and evaluation must use matching frozen inputs")
        for case in cases:
            label = case[0]
            if digest(results / "calibration" / label / "costs.txt") != reference["cost_hashes"][label]:
                raise ValueError(f"{label}: frozen costs were changed")
    if stage in {"session-b", "diagnostics"}:
        previous_stage = "session-a" if stage == "session-b" else "session-b"
        previous = json.loads((results / previous_stage / "session.json").read_text(encoding="utf-8"))
        if not previous["complete"] or previous["frozen"] != frozen:
            raise ValueError(f"{previous_stage} is incomplete or has different frozen inputs")
        if stage == "session-b":
            remaining = matrix["minimum_gap_seconds"] - (now() - datetime.fromisoformat(previous["finished_utc"])).total_seconds()
            if remaining > 0 and not args.wait:
                raise ValueError(f"session B must wait another {remaining:.1f} seconds")
            if remaining > 0:
                print(f"Session A finished. Waiting {remaining:.1f}s before starting B.", flush=True)
                time.sleep(remaining + 1)
            if (now() - datetime.fromisoformat(previous["finished_utc"])).total_seconds() < matrix["minimum_gap_seconds"]:
                raise ValueError("session gap did not reach the protocol minimum")
            cases = list(reversed(cases))
        else:
            cases = [case for case in cases if case[0] in matrix["diagnostics"]]

    destination.mkdir(parents=True, exist_ok=False)
    metadata = {"stage": stage, "complete": False, "started_utc": now().isoformat(), "frozen": frozen,
                "power_start": power(), "platform": platform.platform(), "host": platform.node(),
                "condition_notes": "CPU-only. Thermal state, frequency and background load were not instrumented.",
                "cases": [case[0] for case in cases], "finished_cases": [], "cost_hashes": {}}
    save(destination / "session.json", metadata)
    try:
        recorded([topology, "topology", "--out", destination / "topology"], destination / "topology.log")
        verify_topology(destination / "topology", matrix["plans"])
        count = matrix["calibration_repetitions"] if calibration else matrix["diagnostic_blocks"] if diagnostics else matrix["blocks"]
        mode = "calibrate" if calibration else "diagnostic" if diagnostics else "score"
        for label, split, shape, plan, size, width, work, size_bytes, seed in cases:
            cpus = ",".join(map(str, matrix["plans"][plan]))
            case_dir = destination / label
            costs = results / "calibration" / label / "costs.txt"
            recorded([binary, "--round6", mode, shape, size, width, work, size_bytes, seed, cpus,
                      case_dir, costs, count], destination / (label + ".log"))
            identity, = rows(case_dir / "identity.csv")
            if label in matrix["legacy_checksums"] and identity["output_hash"] != matrix["legacy_checksums"][label]:
                raise ValueError(f"{label}: output checksum differs from Round 4")
            if calibration:
                metadata["cost_hashes"][label] = digest(costs)
            else:
                calibrated, = rows(results / "calibration" / label / "identity.csv")
                for field in ("tasks", "edges", "graph_hash", "input_hash", "output_hash"):
                    if calibrated[field] != identity[field]:
                        raise ValueError(f"{label}: scored and calibrated {field} differ")
            metadata["finished_cases"].append(label)
            save(destination / "session.json", metadata)
        metadata["complete"] = True
    except BaseException as error:
        metadata["failure"] = repr(error)
        raise
    finally:
        metadata["power_end"] = power()
        metadata["finished_utc"] = now().isoformat()
        save(destination / "session.json", metadata)
    print(f"{stage}: {len(cases)} cases completed; {metadata['finished_utc']}", flush=True)


if __name__ == "__main__":
    main()
