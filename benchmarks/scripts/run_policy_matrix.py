"""Run the frozen AetherCore policy matrix and archive fresh evidence."""

import argparse
import csv
import ctypes
from datetime import datetime, timedelta, timezone
import hashlib
import json
import platform
from pathlib import Path
import socket
import subprocess

PLANS = {
    "four": "0,10,12,14",
    "smt-a": "0,1,10,11",
    "smt-b": "12,13,14,15",
    "one": "0",
}
POLICIES = ("fifo", "locality", "contention", "queue-only", "sharing-only", "no-reuse", "contention-v2")
MATRIX = {
    "dev-compute": ("compute", "four", {}),
    "dev-adverse": ("adverse", "four", {}),
    "dev-smt": ("pressure", "smt-a", {}),
    "dev-four": ("pressure", "four", {}),
    "short-four": ("compute", "four", {"steps": 512, "compute": 4}),
    "medium-four": ("compute", "four", {"steps": 128, "compute": 2048}),
    "long-four": ("compute", "four", {"compute": 16384}),
    "short-one": ("compute", "one", {"steps": 512, "compute": 4}),
    "compute-smt": ("compute", "smt-b", {"compute": 16384}),
    "small-smt": ("pressure", "smt-a", {"steps": 48, "bytes": 32768, "loads": 4096}),
    "large-smt": ("pressure", "smt-b", {"steps": 48, "bytes": 8388608, "loads": 131072, "seed": 91}),
    "large-four": ("pressure", "four", {"steps": 48, "bytes": 8388608, "loads": 131072, "seed": 91}),
    "mixed-smt": ("pressure-mixed", "smt-b",
                  {"steps": 48, "bytes": 4194304, "loads": 65536, "compute": 32768, "seed": 91}),
    "mixed-four": ("mixed", "four", {"steps": 16, "bytes": 262144, "loads": 4096, "seed": 91}),
    "hintless-four": ("mixed", "four", {"steps": 16, "bytes": 262144, "loads": 4096, "seed": 91, "hints": "off"}),
    "adverse-wide": ("adverse-wide", "four",
                     {"steps": 48, "regions": 8, "bytes": 1048576, "loads": 32768, "seed": 91}),
    "image-fine": ("image", "four", {}),
    "image-coarse": ("image", "smt-b", {"image-side": 2048, "band-rows": 128}),
    "image-coarse-four": ("image", "four", {"image-side": 2048, "band-rows": 128}),
}
DIAGNOSTICS = ("dev-compute", "dev-adverse", "dev-smt", "dev-four",
               "adverse-wide", "mixed-smt", "image-coarse")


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


def utc():
    return datetime.now(timezone.utc)


def validate_plans(path):
    with path.open(newline="", encoding="utf-8") as source:
        cpus = {r["cpu"]: r for r in csv.DictReader(source)}
    for plan, mapping in PLANS.items():
        cpu_ids = mapping.split(",")
        rows = [cpus[cpu] for cpu in cpu_ids]
        cores = [(r["package"], r["core"]) for r in rows]
        if any(r["allowed"] != "yes" or not r["package"] or not r["core"] or not r["core_class"] for r in rows):
            raise ValueError(f"{plan}: CPUs must be allowed and have reported core/class data")
        if len({r["core_class"] for r in rows}) != 1:
            raise ValueError(f"{plan}: worker classes differ")
        if plan.startswith("smt"):
            if cores[0] != cores[1] or cores[2] != cores[3] or cores[0] == cores[2]:
                raise ValueError(f"{plan}: expected two sibling pairs in worker order")
        elif len(set(cores)) != len(rows):
            raise ValueError(f"{plan}: expected separate cores")


def command(args, log):
    with log.open("w", encoding="utf-8") as output:
        subprocess.run(args, stdout=output, stderr=subprocess.STDOUT, check=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build", required=True, type=Path)
    parser.add_argument("--out", required=True, type=Path)
    parser.add_argument("--previous", type=Path, help="first session directory, required for the independent repeat")
    parser.add_argument("--diagnostics", action="store_true")
    parser.add_argument("--conditions", default="Background workload and thermal state were not measured.")
    args = parser.parse_args()
    if args.out.resolve().is_relative_to(Path(__file__).resolve().parents[2]):
        parser.error("choose a new result directory outside the checkout")
    suffix = ".exe" if platform.system() == "Windows" else ""
    tool = (args.build / f"aether-locality-bench{suffix}").resolve()
    topology = (args.build / f"aether-bench{suffix}").resolve()
    executable_hash = hashlib.sha256(tool.read_bytes()).hexdigest()
    if args.previous:
        if args.diagnostics:
            parser.error("--previous identifies a primary timing session")
        first = json.loads((args.previous / "session.json").read_text(encoding="utf-8"))
        if first["kind"] != "primary" or first["repeat"] or first["executable_sha256"] != executable_hash:
            parser.error("use the same build as the completed first primary session")
        if utc() - datetime.fromisoformat(first["finished_utc"]) < timedelta(minutes=10):
            parser.error("wait at least ten minutes from the first session's finish time")
    args.out.mkdir(parents=True, exist_ok=False)
    names = list(DIAGNOSTICS if args.diagnostics else MATRIX)
    if args.previous:
        names.reverse()
    record = {
        "kind": "diagnostic" if args.diagnostics else "primary",
        "repeat": args.previous is not None,
        "started_utc": utc().isoformat(),
        "host": socket.gethostname(),
        "platform": platform.platform(),
        "power_start": power(),
        "conditions": args.conditions,
        "executable_sha256": executable_hash,
        "configuration_order": names,
        "invocations": [],
    }

    def save():
        (args.out / "session.json").write_text(json.dumps(record, indent=2) + "\n", encoding="utf-8")

    save()
    command([str(topology), "topology", "--out", str(args.out / "topology")], args.out / "topology.log")
    validate_plans(args.out / "topology" / "cpus.csv")
    for name in names:
        shape, plan, overrides = MATRIX[name]
        for trace in ((False, True) if args.diagnostics else (False,)):
            label = f"{name}-{'on' if trace else 'off'}" if args.diagnostics else name
            options = ["--round4", "--shape", shape, "--cpus", PLANS[plan],
                       "--pairs", "2" if args.diagnostics else str(2 * len(POLICIES))]
            for key, value in overrides.items():
                options.extend((f"--{key}", str(value)))
            if trace:
                options.append("--trace")
            options.extend(("--out", str(args.out / label)))
            print(label, flush=True)
            record["invocations"].append({"label": label, "options": options})
            save()
            command([str(tool), *options], args.out / f"{label}.log")
            with (args.out / label / "placements.csv").open(newline="", encoding="utf-8") as source:
                rows = list(csv.DictReader(source))
            observed = [(row["policy"], row["requested_cpu"], row["startup_observed_cpu"], row["status"]) for row in rows]
            expected = [(policy, cpu, cpu, "pinned") for policy in POLICIES for cpu in PLANS[plan].split(",")]
            if observed != expected:
                raise ValueError(f"{label}: pin or startup CPU mismatch")
    record["power_end"] = power()
    record["finished_utc"] = utc().isoformat()
    save()


if __name__ == "__main__":
    main()
