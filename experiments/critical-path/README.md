# Critical-path scheduling experiment

**Optional experiment.** The [patch](critical-path.patch) adds an explicit priority policy to a separate checkout. The root build contains the qualified core only. FIFO remains the default in both trees.

## Ordering and costs

For every vertex, compute its cost plus the greatest rank of any immediate successor, using zero for the empty maximum. The iterative reverse topological pass takes O(V + E) time. An immutable prepared object associates the ranks with one graph. A heap chooses the highest rank among ready tasks and breaks ties by earliest ready admission. Dependency publication, claims, pinning, draining and worker shutdown use the existing execution path.

- **Unit** uses one per node. **Supplied** accepts one positive 64-bit estimate per insertion index. The benchmark uses compute iterations, dependent loads or weighted pixel work. These estimates use a separate scale from the core's ordinal hints.
- **Measured** freezes the per-task median of five verified traced FIFO executions after an untraced warm-up, floored at 100 ns. The calibration cost is separate. In the preserved calibration, 8,720 of 53,165 durations rounded to zero before flooring.
- Perturbed and deliberately misleading estimates test sensitivity. Perturbed weights divide even task IDs by four, floored at one, and multiply odd IDs by four. Misleading weights use one plus the largest estimate divided by the task estimate. Independent side roots in gating and uneven graphs instead use 256 times the largest estimate. The [matrix](matrix.json) records the exact inputs.

In a generated copy, given a built `graph`, select the policy explicitly.

```cpp
aether::ExecutorOptions options;
options.workers = 4;
options.policy = aether::SchedulingPolicy::critical_path;
aether::Executor pool(options);
const auto ranks = graph.prepare_priorities();
pool.run(graph, ranks);
```

Pass a vector of positive `std::uint64_t` estimates to `prepare_priorities` for weighted ranks. Empty input selects unit cost. Wrong counts, zero entries, overflow and priorities for another graph are rejected. Keep the graph and prepared object alive through each call. Reuse the ranks until estimates change.

## Findings

The [independent analysis](RESULTS.md) covers 2,160 samples in 360 blocks across two Windows sessions. A repeatable direction needs a paired median of at least 1.05 and 9 of 12 wins in each session. Of 75 execution-only comparisons against FIFO, 30 favored priority scheduling, 23 favored FIFO and 22 were mixed.

| Workload | Winner | A | B |
| --- | --- | ---: | ---: |
| Held-out four-worker SMT gate | Supplied costs over FIFO | 3.281× | 2.949× |
| Wide short tasks | FIFO over perturbed costs | 2.368× | 1.986× |

Each row had 12/12 wins in both sessions. All modes lost on the three irregular graphs. The image results were mixed. Measured costs showed no repeatable advantage over supplied estimates.

The synchronous execution timer includes heap maintenance. Graph construction, pool startup, rank preparation and output verification are separate. Per-case, mode and session median preparation was 2.40–24.15 µs. First use adds preparation to execution. Estimates for 10 or 100 uses divide preparation by that count. Measured-cost deployments also pay for calibration unless estimates are already available.

## Reproduce the experiment

Start at the **public root** with Python 3.10+, Git and the [core prerequisites](../../README.md#build-and-check). The [helper](materialize.py) refuses existing or in-tree destinations. It copies build inputs, the runner and analyzer, the protocol and the matrix. It runs `git apply --check` before applying the patch inside the new directory. It does not initialize a repository.

```powershell
$d = Join-Path $env:TEMP ("aether-cp-" + [guid]::NewGuid())
python -B experiments/critical-path/materialize.py "$d/source"
cmake -S "$d/source" -B "$d/build" -G "MinGW Makefiles" -DCMAKE_BUILD_TYPE=Release
cmake --build "$d/build" --parallel 4
ctest --test-dir "$d/build" --output-on-failure
```

On Linux use the same Python steps with Linux paths and omit `-G "MinGW Makefiles"`. Use a separate external destination for the source, build and replay files.

To replay historical results, run `python -B experiments/critical-path/analyze.py --evidence-root /path/to/evidence --out ../aether-cp-replay`. The [reproduction guide](../../docs/reproducibility.md#verify-and-replay-the-archived-data) describes the bundle layout. The analyzer checks the original protocol, matrix and stage digests. Detailed benchmark evidence and historical validation records are preserved separately and are available on request.

For a separate new campaign on matching Windows hardware only, run the generated `run.py` once per stage in order, `calibration`, `session-a`, `session-b --wait`, then `diagnostics`. Pass `--build "$d/build" --results "$d/new-results"` to each invocation. Analyze the new captures with the generated `analyze.py --results` and an explicit fresh `--out`. New stages bind this guide, the matrix and the runner by digest. The runner verifies the recorded CPU class and relationships.

## Provenance and qualification

The patch targets the cleaned core. It adds rank preparation, heap dispatch, the benchmark adapter and tests. The archived session records identify the historical Windows timing executable, runner, protocol and matrix.

Historical Windows Release and Debug each passed 25/25 CTest entries. The focused Debug repeats covered failure, simultaneous completion and critical-path concurrency. The current materialized copy passed 25/25 in Release. Linux and sanitizer coverage are unassessed for this experiment. The gains on gated workloads and regressions on wide and irregular graphs support keeping the policy experimental. [Consolidated validation](../../docs/validation.md#platform-and-configuration-coverage)
