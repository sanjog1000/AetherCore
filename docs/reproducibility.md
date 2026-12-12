# Reproduce the checks

Use Python 3.10 or later with the standard library. Git is required for the optional experiment. Run the examples from the checkout root. You can also call the scripts by absolute path from another working directory. Use external paths for builds and generated results.

## Verify and replay the archived data

Run `python -B tools/verify_evidence.py` to check local links without historical inputs.

Supply `--evidence-root` to replay from a separate bundle that preserves the following relative paths. Replace `/path/to/evidence` with the directory containing `benchmarks/`, `docs/` and `experiments/`.

| Bundle path | Expected inputs |
| --- | --- |
| `benchmarks/results/` | Case directories with samples, parameters, placements and topology. Includes CPU characterization, executor baseline, locality, contention, and both primary sessions and trace sets under `policy-comparison/`. |
| `benchmarks/analysis/` | Original contention audit, policy summary and independent audit to compare with regenerated results. |
| `docs/validation/` | Linux archive and checksum companion, plus `windows-historical/` application captures. |
| `experiments/critical-path/evidence/` | For `--experiment`, original `PROTOCOL.md`, raw calibration, primary sessions and diagnostics under `results/`, and frozen tables under `analysis/`. |

Detailed benchmark evidence and historical validation records are preserved separately and are available on request.

```sh
python -B tools/verify_evidence.py --evidence-root /path/to/evidence
python -X utf8 -B benchmarks/scripts/replay.py --evidence-root /path/to/evidence --out ../aether-replay
python -X utf8 -B benchmarks/scripts/replay.py --evidence-root /path/to/evidence --out ../aether-replay-all --experiment
```

Replay checks the archived CPU, executor, locality, contention, policy and trace results and Windows application captures. It performs no timed collection. Comparisons with frozen CSV tables are byte-exact. Generated Markdown allows CRLF/LF differences. Early floating-point reconstruction uses relative tolerance 10⁻¹² and absolute tolerance 10⁻¹⁸. Checksums are exact integers.

Individual historical analysis commands use the same bundle layout.

```sh
python -X utf8 -B benchmarks/scripts/analyze_policies.py --evidence-root /path/to/evidence --audit
python -X utf8 -B benchmarks/scripts/analyze_dispatch.py --evidence-root /path/to/evidence
python -X utf8 -B benchmarks/scripts/audit_policies.py --evidence-root /path/to/evidence --regenerated ../aether-primary
python -B benchmarks/scripts/verify_outputs.py --evidence-root /path/to/evidence
```

## Build and verify new outputs

Start with the [quick start](../README.md#build-and-check). For assertion-enabled Debug, use a second build directory and configure with `-DCMAKE_BUILD_TYPE=Debug -DCMAKE_CXX_FLAGS=-D_GLIBCXX_ASSERTIONS`. Build and test as for Release. Use `ctest --test-dir <build> -V` to inspect platform subchecks. To verify both grayscale sizes, run the image tool with `--image-side 67` and `--image-side 1024`, keeping `--band-rows 8 --pairs 2`. The [output checker](../benchmarks/scripts/verify_outputs.py) accepts a directory of Release and Debug captures with `--captures`. It expects `release-pipeline.log`, `release-smoke/`, `release-image-small/`, `release-image-large/`, the two image logs, and corresponding `debug-` names.

## Repeat the policy matrix

Use `aether-bench topology` before explicit placement. For a custom run, pass `--cpus` with comma-separated allowed IDs in worker order and omit `--workers` and `--placement`. Inspect affinity results in `placements.csv`. For the frozen matrix use a Release build, the [runner](../benchmarks/scripts/run_policy_matrix.py) and matching CPU relationships from the [protocol](../benchmarks/protocol.md).

```sh
python -B benchmarks/scripts/run_policy_matrix.py --build "$b" --out ../aether-session-a
# Wait a minimum of ten minutes from the end of session A.
python -B benchmarks/scripts/run_policy_matrix.py --build "$b" --out ../aether-session-b --previous ../aether-session-a
python -X utf8 -B benchmarks/scripts/analyze_policies.py --first ../aether-session-a --second ../aether-session-b --csv ../aether-new-tables
```

For other hardware, adapt the CPU plans in a separate source copy and retain the corresponding analyzer and topology with the new data. Record unavailable relationships as such. For historical diagnostics the pre-refinement timing came from an earlier executable. Replay uses its retained traces. [Experimental campaign and replay](../experiments/critical-path/README.md#reproduce-the-experiment)

## Snapshot provenance

The historical Linux input ZIP had SHA-256 `b592d672785d53977d657ba3d4c38b78157c1bd761eb56fd9af8632b40062377`. The reference identifies that input snapshot. The separately preserved Linux evidence archive preserves the output and diagnostic record, including the original CRLF/LF Markdown mismatch and corrected replay. The archive is 160,992 bytes and has SHA-256 `21745be9d9719c0089f8fb0ce4a7e74f79abb8f995650419f0d2bce3d58bc5c9`. Paths and commands captured inside it describe the historical guest. [Source and platform coverage](validation.md)
