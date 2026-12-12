# Scheduling and placement

The [public options](../include/aether/scheduling.hpp) select four scheduling policies. The [benchmark](../tools/locality_bench.cpp) also exposes three controlled variations of the original contention policy.

## FIFO

The default shared queue starts with roots in insertion order. A successful completion appends newly ready successors in edge declaration order. A worker claims the head under the mutex. Claim order does not prescribe the order in which callbacks start or finish.

## Locality

The scheduler compares up to eight ready entries with idle workers. Its per-run history has 1,024 direct-mapped slots keyed by region ID. A trusted completion records the worker and completion sequence. A collision can evict a record. An untrusted completion invalidates a matching record. A match counts while its age is below 512 completions.

Each matching region scores 4 on the same trusted worker, 3 for a shared L1, 2 for L2 and 1 for a higher shared cache. Only the strongest reported data or unified cache relationship counts per pair. Unknown relationships contribute zero. Region access modes do not change the score or order conflicting memory accesses. Add edges for those accesses.

Highest summed score wins. Ties keep the earliest queue position and then the lowest idle worker index. Without a positive match, reserve the head for the first idle worker. This differs from FIFO's unreserved worker race.

## Contention

For each eligible pair, maximize **reuse points − queue penalty − sharing penalty**. Workers with occupied slots are ineligible. Position and worker ties use the same order as locality.

- Queue penalty is `4 × zero-based queue offset × candidate work units`. An absent estimate uses 2. This estimates the cost of bypassing older tasks using the candidate's own work.
- Sharing penalty is twice the sum of link strengths to active peers of the same pressure class, capped at 32. Compute uses strength 3 for reported siblings. Memory uses the cache strengths above. Unknown pressure scores zero. Reservations count as active until completion.
- With no useful history or active sharing penalty the head and first idle worker suffice. The v2 refinement skips pressure bookkeeping for a class with no links anywhere in the worker map. It leaves the score formula unchanged.

| Benchmark label | Queue | Sharing | Reuse |
| --- | --- | --- | --- |
| `contention` and `contention-v2` | on | on | on |
| `queue-only` | on | off | on |
| `sharing-only` | off | on | on |
| `no-reuse` | on | on | off |

Use `ExecutorOptions::contention` to control these terms. Changing one term can alter future assignments, completions and histories. An ablation measures the outcome of that whole policy.

## Progress and placement

Each bypass increments the count of every older skipped entry. An entry at the limit remains eligible and ends the search window. Locality uses four. Contention accepts `max_bypasses` from zero to four, default four. Zero forces head order but still permits worker selection. The bound concerns queue bypasses, with no wall-clock deadline.

Automatic placement scans allowed CPUs, postpones reported siblings, and leaves excess workers without requests. A pin contributes to scores only when requested, reported successful and consistent with any available startup observation. Failed pins and missing topology reduce usable information. Endpoint observations cannot show continuous residency. The locality benchmark defaults to automatic placement, whereas the core constructor defaults to unpinned.

The [implementation](../src/runtime/executor.cpp), [relationship weights](../src/runtime/scheduling.cpp) and [bounds](../src/runtime/scheduling.hpp) define these rules. Even a valid hint can delay a gate or add more dispatch work than it saves. [Measured regressions](benchmarking.md#results-on-the-recorded-host)
