# Two-session policy comparison protocol

Recorded before the two-session performance evaluation. Seed 42 unless listed. Compare FIFO (the core default), locality, original contention, queue-only, sharing-only (queue debit off, reuse on) and no-reuse (queue and sharing on). If diagnosis supports one targeted change, include its versioned variant in every primary block. Preserve every archived trial.

## Hardware and sessions

Use the native Windows Release build for timing. Rediscover topology and affinity before each session. For this host the allowed snapshot exposes 0–17 and the following class-1 plans. Use the same logical CPUs in the same order for every policy within a configuration.

| Plan | Worker CPUs |
| --- | --- |
| Four distinct cores | 0,10,12,14 |
| SMT A | 0,1,10,11 |
| SMT B | 12,13,14,15 |
| Single | 0 |

Abort a primary comparison if the relevant CPU relationships or matching confirmed pins cannot be verified. Record UTC session start/end, power scheme, compiler/build, OS and topology, and any observed background or power conditions. Repeat the complete primary matrix with the same executable and clean processes after a minimum of ten minutes from the end of the first session. No concurrent benchmark jobs. Keep all samples, including noisy ones. Thermal state, clock frequency and background activity are observational.

## Frozen configurations

Synthetic defaults are 64 steps, four region groups, 524288 bytes per region, 16384 long loads, 256 mixing rounds. Pressure uses two allocated chains with two long readers then a short join per stage. Adverse uses two chains and 256 loads per task: a producer releases an older cold gate plus younger hot work. Graph IDs and all overrides are below. Memory chains are randomized cycles of four-byte nodes. Loads follow successive dependent links. An allocation size bounds the available data, and the configured finite walk can touch only a subset.

| ID | Workload | Plan | Overrides |
| --- | --- | --- | --- |
| dev-compute | compute | Four | none |
| dev-adverse | adverse | Four | none |
| dev-smt | pressure | SMT A | none |
| dev-four | pressure | Four | none |
| short-four | compute | Four | 512 steps, 4 rounds |
| medium-four | compute | Four | 128 steps, 2048 rounds |
| long-four | compute | Four | 64 steps, 16384 rounds |
| short-one | compute | Single | 512 steps, 4 rounds |
| compute-smt | compute | SMT B | 64 steps, 16384 rounds |
| small-smt | pressure | SMT A | 48 steps, 32768 bytes per region, 4096 loads |
| large-smt | pressure | SMT B | 48 steps, 8388608 bytes per region, 131072 loads, seed 91 |
| large-four | pressure | Four | same inputs as large-smt |
| mixed-smt | pressure-mixed | SMT B | 48 steps, 4194304 bytes per region, 65536 loads, 32768 rounds, seed 91 |
| mixed-four | mixed | Four | 16 steps, 262144 bytes per region, 4096 loads, seed 91 |
| hintless-four | mixed | Four | same as mixed-four with all hints off |
| adverse-wide | adverse-wide | Four | 48 steps, eight groups, 1048576 bytes per region, 32768 long loads, seed 91 |
| image-fine | image | Four | 1024-square, eight rows per band |
| image-coarse | image | SMT B | 2048-square, 128 rows per band |
| image-coarse-four | image | Four | same inputs as image-coarse |

The first four are development configurations. The others are held out from refinement selection. The mixed-pressure graph uses one compute and one memory long task before each join. The wider adverse graph has a second cold task that must complete before the next stage and hot readers that can bypass it. The image pipeline normalizes input pixels, applies a clamped 3×3 box filter, and aggregates band totals. Neighbor-band producer edges supply halos. Its separate sequential passes verify every output pixel and the aggregate. Three 16-bit planes allocate 6 MiB and 24 MiB at the two image sizes, exclusive of the sequential reference and graph. This spans a fine-grained overhead case and a larger case with first-pass and neighbor reuse. The tested pressure allocations span below the reported 48 KiB L1 and above the 2 MiB private L2. The image allocation also crosses the reported 18 MiB LLC. Allocation and actual cache residency are distinct.

## Run order and diagnostics

One warm-up per policy and graph. Time graph execution from entry to Executor::run through completion wait. Build the graph, initialize or reset buffers, create pools, and verify outputs outside that interval. Use two full counterbalanced rotations per configuration (12 blocks for six variants or 14 for seven), forward then reverse. Session two reverses configuration order and uses the same matched block design. Archive exact integer checksums, times, rates, mappings, order, and workload parameters. The legacy tool provides a direct topological reference for synthetic cases. Run diagnostics with two matched blocks per case unless using the legacy tool, where three blocks are used. Before any refinement, collect trace on/off pairs for dev-compute and dev-adverse, plus traces for dev-smt and dev-four. Use matched on/off timing as an estimate of instrumentation cost. After any change, repeat those trace comparisons and add trace on/off for adverse-wide, mixed-smt and image-coarse. Compare dispatch order versus the oldest ready task, region/queue/sharing points, ready-to-assigned and start-to-end durations, worker assignments, observed endpoint CPUs and overlaps. Compare choices with FIFO or an ablation by matching task IDs and report this as an observed assignment difference across runs. Ready and idle sets can evolve differently.

## Interpretation fixed before timing

Primary unit is a block within a configuration and session. Ratios are paired baseline seconds divided by policy seconds. Report per-session median, MAD and wins, along with elapsed time and throughput. Report dispersion between session medians separately. Treat a direction as repeatable only if **each independent session** has a paired median at least 1.05 in that direction and at least 75% of blocks favor it (9/12 or 11/14). Smaller or conflicting effects are mixed or unsupported, with the measurements retained. Compare full contention directly with both sharing-only and no-reuse. Claim added value only if it clears the same rule against the stronger simple baseline. A refined policy should recover its targeted loss with this rule and avoid a reproducible loss in a previously favorable regime. Keep FIFO general default unless an alternative improves tested regimes with no reproducible regression, with explicit opt-in regimes supported by the measured effect. Report absolute elapsed deltas per task for the duration sweep and trace decision durations separately. Report medians and dispersion, with no tail percentile. Infer placement from endpoint CPU observations and overlapping task intervals. Specific hardware mechanisms require appropriate counters and otherwise remain unverified.
