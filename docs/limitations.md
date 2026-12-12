# Limits of the evidence

- **Graph model.** The builder fixes a DAG before submission. Hints express reuse opportunities and cost estimates. Only dependencies and application synchronization protect shared accesses. Captured objects can retain changes after failure.
- **Dispatch.** FIFO orders claims. A ready task can still wait for a worker. Bypassing bounds apply to the heuristic queue search. They cannot bound callback duration, OS scheduling delay or wall-clock latency. The pool serializes scheduling and completion bookkeeping.
- **Hardware.** Windows discovery and binding target a 64-bit process with one processor group. Linux uses the exposed topology and affinity mask. Missing records, virtualization or later affinity changes can invalidate assumptions. The available CPU list can be smaller than the online list.
- **Placement.** A pin status and CPU IDs at startup or callback boundaries are snapshots. They cannot prove uninterrupted residence, cache hits or a particular source of interference.
- **Generalization.** The performance data come from one laptop with selected CPU plans. Clocks, thermal state and background activity were uncontrolled. Agreement thresholds are descriptive. Colab checks establish portability in the recorded guest, with no extra performance replication.
- **Safety.** No usable ThreadSanitizer project result exists. Windows trap instrumentation covers a subset of the checks available with a sanitizer runtime. The [validation record](validation.md) distinguishes each build and its omissions.

## Optional Linux counters

On a Linux host with permitted performance events, `perf stat` can wrap a command such as `perf stat -- "$b/aether-bench" smoke` after the [Linux build](../README.md#linux-shell). Record event availability, multiplexing, CPU class and placement. This optional diagnostic was not used to establish the reported scheduler outcomes. The claims are based on elapsed time and recorded dispatch behavior.
