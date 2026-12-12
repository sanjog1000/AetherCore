# Benchmark methods and results

## What runs

| Tool | Workload and measurement | Evidence |
| --- | --- | --- |
| `aether-bench` | Dependent pointer traversal in ns/access, sequential reads and writes in bytes/s, paired baseline and competing-worker latency. Decimal GB/s divides by 10⁹. | External evidence |
| `aether-executor-bench` | Chain, independent tasks, linked diamonds and integer mixing. Compare FIFO with direct topological execution on identical inputs. Graph construction, pool startup, buffer reset and output verification are outside the timed interval. Verify complete output arrays. | External evidence |
| `aether-locality-bench` | Region reuse, compute, mixed fork/join and adverse gates. Alternate FIFO and locality within pairs. | External evidence |
| `--round3` | Six variants on mixed, adverse, pressure, compute, uneven and hintless graphs. Two long readers followed by a short join expose placement choices. | External evidence |
| `--round4` | Adds v2, mixed pressure, wider adverse gates and the grayscale pipeline. The frozen matrix varies task size, region footprint, topology and image granularity. | [Protocol and exact inputs](../benchmarks/protocol.md) |

The pointer walk follows a randomized single cycle. A finite traversal can touch less than its allocation. Bandwidth counts the requested bytes per pass. Cache-line traffic and memory-controller traffic can differ from that total. Contention pairs alternate phase order. Compare loaded and baseline values within a pair.

The [image example](../examples/image_pipeline.cpp) normalizes synthetic grayscale pixels, applies a clamped 3 × 3 box filter and sums band totals. Neighboring producer edges supply boundary rows. A separate sequential filter checks all pixels and the aggregate after every run. With seed 42 and eight-row bands the independent [output checker](../benchmarks/scripts/verify_outputs.py) gives the following references.

| Side | Unsigned checksum | Pixel sum |
| ---: | ---: | ---: |
| 67 | `8159951364074868076` | 8,895,813 |
| 1,024 | `15219088831290872127` | 2,080,662,272 |

## Matched comparison

The two final sessions used the same Windows Release executable on one Intel Core Ultra 5 125H. Session B started 602.24 seconds after A ended and reversed configuration order. The archived session records identify the common executable hash, workload order, and environment.

Four configurations informed development. Fifteen were held out from refinement selection. Each configuration has one warm-up per policy followed by 14 matched blocks per session. Each block runs all seven variants, rotating starting slots and reversing direction after seven blocks. This yields 532 blocks and 3,724 timed observations. The two sessions measure repeatability on this host. The environment and available CPU relationships are shared across the two sessions.

The clock covers synchronous `Executor::run` from entry through the completion wait, including per-run dependency setup. Construction, worker startup, reset, warm-up and reference verification are outside. The analyzer checks worker order and pins, graph dimensions, input parameters, policy settings, block order and exact integer output checksums. Keep checksums as decimal strings or unsigned integers.

- Elapsed files use seconds. The [headline table](../benchmarks/RESULTS.md) shows FIFO milliseconds and paired ratios. Rates use tasks per second.
- Divide baseline seconds by candidate seconds **within each block**. A ratio above one favors the candidate. Report median, median absolute deviation from that median (MAD), wins and the difference between session medians.
- A repeatable direction requires a median of at least 1.05 and at least 11 of 14 wins in **each** session. All other comparisons are classified as mixed. The threshold is an engineering repeatability rule and does not establish statistical significance. For an even sample count the median of reciprocals can differ from the reciprocal of a median. The independent [audit](../benchmarks/RESULTS.md#independent-audit) recalculated both directions and changed zero classifications.
- Primary runs are untraced. Diagnostic traces add clock reads, CPU observations and bookkeeping. The initial development compute trace had a 2.053× median on/off ratio under FIFO. The [diagnostic tables](../benchmarks/results/diagnostics.md) separate instrumented and clean measurements.

## Results on the recorded host

| Comparison | Session A | Session B | Interpretation |
| --- | ---: | ---: | --- |
| FIFO / v2, small SMT | 1.2126 | 1.2138 | v2 won 11 and 13 blocks |
| Original contention / v2, short compute | 2.6256 | 2.8675 | Avoiding irrelevant pressure work helped relative to the original heuristic |
| FIFO / v2, wider adverse graph | 0.7500 | 0.7634 | FIFO won both sessions against all six alternatives |
| FIFO / v2, fine-band image | 0.9115 | 0.8815 | FIFO won 12 blocks in each session |

The original contention policy showed no repeatable advantage over both simple sharing ablations under the protocol. Across all 399 ordered table rows there were 22 candidate wins, 31 baseline wins and 346 mixed outcomes. These counts depend on the table's orientation. See [all comparisons](../benchmarks/results/comparisons.csv), [elapsed data](../benchmarks/results/elapsed.csv) and [replay instructions](reproducibility.md).
