# AetherCore

AetherCore is a CPU-only C++20 runtime for executing directed acyclic task graphs on Windows and Linux. A persistent worker pool runs tasks as their dependencies complete. The repository also includes CPU measurement tools and benchmarks for studying how dispatch order and worker placement affect elapsed time.

- The graph builder validates dependencies and rejects cycles. Validated graphs and executors support sequential reuse and reject overlapping use.
- FIFO is the default. Locality, contention and contention v2 are opt-in policies with bounded bypassing. The benchmark exposes three ablations of the original contention policy.
- Workers can run unpinned, use automatic placement or request specific CPUs. The runtime records affinity status and falls back when a pin cannot be established. Optional traces record dispatch decisions, timings, CPU observations and task outcomes.
- When a callback fails, the executor stops claiming tasks once it records the failure. It waits for claimed work to drain before propagating the exception.
- The CPU suite measures topology, dependent-load latency, bandwidth and interference. The grayscale example checks every output pixel and the aggregate against a sequential reference.

## Run a graph

```cpp
#include "aether/executor.hpp"
#include <iostream>
#include <utility>

int main() {
    int input = 0, twice = 0, square = 0, result = 0;
    aether::TaskGraphBuilder b;
    auto start = b.add_task([&] { input = 7; });
    auto left  = b.add_task([&] { twice = 2 * input; });
    auto right = b.add_task([&] { square = input * input; });
    auto join  = b.add_task([&] { result = twice + square; });
    b.add_dependency(start, left);
    b.add_dependency(start, right);
    b.add_dependency(left, join);
    b.add_dependency(right, join);
    const auto graph = std::move(b).build();
    aether::Executor pool(2);
    pool.run(graph);
    std::cout << result << '\n';
    return result == 63 ? 0 : 1;
}
```

The branches write separate values. The join reads both after they complete. The [complete example](examples/dependent_pipeline.cpp) includes error handling. If your CMake project adds this checkout as a subdirectory, link your application to `aether_runtime`.

## Build and check

Run these commands from the checkout root. Use CMake 3.20 or later, CTest, a GNU-style GCC or Clang toolchain with C++20 and thread support, and a compatible build tool.

### Windows PowerShell

Put native UCRT64 GCC, `mingw32-make`, CMake and CTest on PATH. The Windows checks used GCC 14.2 with CMake 3.31.5.

```powershell
$b = Join-Path $env:TEMP ("aether-" + [guid]::NewGuid())
cmake -S . -B $b -G "MinGW Makefiles" -DCMAKE_BUILD_TYPE=Release
cmake --build $b --parallel 4
ctest --test-dir $b --output-on-failure
& "$b/aether-dependent-pipeline.exe"
& "$b/aether-bench.exe" smoke --out "$b/smoke"
& "$b/aether-locality-bench.exe" --round4 --shape image --workers 4 --placement none --image-side 67 --band-rows 8 --pairs 2 --out "$b/image"
```

### Linux shell

Use native GCC or Clang and Make or Ninja with CMake. The recorded Linux checks used GCC 13.3.

```sh
b=$(mktemp -d)
cmake -S . -B "$b" -DCMAKE_BUILD_TYPE=Release
cmake --build "$b" --parallel 4
ctest --test-dir "$b" --output-on-failure
"$b/aether-dependent-pipeline"
"$b/aether-bench" smoke --out "$b/smoke"
"$b/aether-locality-bench" --round4 --shape image --workers 4 --placement none --image-side 67 --band-rows 8 --pairs 2 --out "$b/image"
```

The graph prints **63**. The image benchmark verifies the sequential reference for every policy run. Use a fresh directory for each export.

## Choose a policy and placement

Construct an `aether::ExecutorOptions` to choose a `SchedulingPolicy` and `PlacementMode`. `Executor(count)` uses unpinned FIFO. Set `options.placement` to `automatic` to let AetherCore select allowed CPUs, or to `explicit_cpus` and supply one allowed CPU per worker in `options.cpus`. Inspect `worker_placement()` for actual pin status. The benchmark accepts `--placement none`, `--placement auto` or `--cpus` with IDs in worker order. [API contracts and an options example](docs/api.md#options-and-traces) · [Scheduling policies and ablations](docs/scheduling.md)

## Measured results

On a Core Ultra 5 125H, contention v2 was **1.21×** faster than FIFO in both sessions on the held-out small SMT pressure case. FIFO beat all six alternatives on the wider adverse graph and beat v2 on the fine-band image. The results depend on workload and placement, so FIFO remains the general default. [Independent paired results](benchmarks/RESULTS.md#independent-audit) · [Benchmark methods](docs/benchmarking.md)

## Validation and reproduction

The current Windows Release build passed **22/22** CTest entries. The preceding assertion-enabled Windows Debug build also passed **22/22**. The earlier Linux snapshot passed **22/22** entries in Release, Debug and runtime-backed ASan/UBSan, with platform and topology omissions. ThreadSanitizer failed during initialization. Project race detection remains unassessed. [Validation and platform coverage](docs/validation.md)

- [Architecture](docs/architecture.md) · [API](docs/api.md) · [Limitations](docs/limitations.md)
- [Browse benchmark summaries](benchmarks/README.md) · [Reproduce the analysis with Python](docs/reproducibility.md)
- [Experimental critical-path scheduling](experiments/critical-path/README.md) requires a separately patched copy. The root build contains the qualified core.

Detailed benchmark evidence and historical validation records are preserved separately and are available on request.

Licensed under the [MIT License](LICENSE).
