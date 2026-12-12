# Validation

The qualified core is the root C++ runtime, measurement tools, examples and tests. The public source preserves the earlier comment cleanup, which was checked by comparing GCC-preprocessed code with the original core. Detailed benchmark evidence and historical validation records are preserved separately and are available on request. Runtime code, headers and tests retain the qualified implementation. The critical-path patch is exercised in a separately generated source tree.

## Platform and configuration coverage

CTest counts registered entries. Some entries contain optional platform or topology checks.

| Scope | Configuration | Result |
| --- | --- | --- |
| Current public core, native Windows | Release | 22/22 |
| Preceding public snapshot, native Windows | Debug with `_GLIBCXX_ASSERTIONS` | 22/22 |
| Preceding public snapshot, relocated Windows checkout | Release | 22/22 |
| Historical native Windows snapshot | Release, assertion-enabled Debug, and UBSan trap | 22/22 each |
| Historical Linux core in the two-vCPU Colab guest | Release, assertion-enabled Debug, and runtime-backed ASan/UBSan | 22/22 each |
| Historical Linux TSan probe | Compile and link completed. Initialization failed with `unexpected memory mapping` and exit 66. | Project race detection unassessed |
| Critical-path experiment, historical native Windows | Release and Debug | 25/25 each |
| Critical-path experiment, current public patch on Windows | Release | 25/25 |
| Critical-path experiment | Linux and sanitizers | Unassessed |

The current and preceding native Windows builds used UCRT64 GCC 14.2, CMake/CTest 3.31.5 and MinGW Makefiles. The Windows restricted process-mask check ran with one allowed CPU and two workers, and the cache-only pressure guard ran with a reported pair. The earlier contention test log records the smaller test suite captured with the original contention measurements. The historical focused Windows Debug checks passed repeated failure, reuse and scheduling tests. The historical Linux run used Ubuntu 24.04.5 and GCC 13.3 in a CPU-only guest with two exposed logical CPUs. Linux omitted the Windows process-mask subcheck. The guest topology also lacked distinct cache weights, a cache-only pair, and a sibling-plus-separate-CPU arrangement. A separate one-CPU Linux run verified one pinned worker and one fallback across all seven variants. The corresponding archive records are `release-ctest.log`, `debug-ctest.log` and `one-cpu-verified.log` under `colab-evidence/`. The historical Windows sanitizer runtime probes could not link. Windows trap mode supplies narrower instrumentation.

## Correctness coverage

- The [runtime tests](../tests/runtime_tests.cpp) exercise builder validation, dependency ordering and publication, exactly-once execution, simultaneous predecessor completion and successor admission. They test claim stopping, exception propagation, draining, sequential reuse, overlapping-use rejection and shutdown.
- The [locality tests](../tests/locality_tests.cpp) and [contention tests](../tests/contention_tests.cpp) exercise scheduling choices, topology and affinity fallback, including guards for platform and hardware availability.
- The dependent pipeline produced **63** in the fresh Release build. The preceding public snapshot also verified the README example and the dependent pipeline in its Release and Debug checks. In each configuration the CPU smoke checker validated 16 samples in six series. For each 67 × 67 and 1,024 × 1,024 image it validated 14 samples across all seven variants, exact unsigned checksums and an independently computed pixel sum. The image tool also verifies every output pixel against its sequential reference. [Image reference values](benchmarking.md#what-runs)

## Reproduction and limits

Use the [quick start](../README.md#build-and-check) and [reproduction guide](reproducibility.md). The focused Windows checks cover Release correctness. The historical analysis replays from the external bundle. Linux correctness in the guest does not reproduce the Windows laptop timing results. Guest topology describes the guest, and endpoint CPU observations cannot attribute cache effects without appropriate hardware evidence.

A passing test suite does not prove race freedom. ASan/UBSan and TSan exercise different classes of errors. The TSan initialization failure leaves project race detection unassessed. Policies that improve some workloads can regress on others. [Measured regressions](benchmarking.md#results-on-the-recorded-host) · [Other limitations](limitations.md)
