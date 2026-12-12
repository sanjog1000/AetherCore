# Core API

## Public API and execution semantics

Include [aether/executor.hpp](../include/aether/executor.hpp). The [graph header](../include/aether/task_graph.hpp) and [scheduling types](../include/aether/scheduling.hpp) define the remaining public types. All names below belong to `aether`.

| Operation | Contract |
| --- | --- |
| `TaskGraphBuilder::add_task` | Accepts a nonempty `std::function<void()>`. The returned `TaskId` has a zero-based insertion index. Serialize builder calls externally. |
| `add_dependency(a, b)` | Orders a before b. Default, foreign and self handles are rejected immediately. Duplicate edges and cycles fail at validation or build. |
| `declare_region(task, use)` | Up to eight distinct nonzero region IDs per task. Use read, write or read_write once per ID. Hints never create dependencies. |
| `set_task_cost(task, hint)` | One estimate per task, work units 1–8 and pressure unknown, compute or memory. Omission uses internal zero as an absence marker. |
| `validate()` and `std::move(builder).build()` | Validate without consuming, or validate and consume on success. Earlier indices remain usable for diagnostics. Graphs expose `size()`, `edge_count()` and `regions(index)`. |
| `Executor(count)` | Starts 1–256 persistent workers, unpinned and FIFO. The options constructor accepts placement and policy choices. |
| `run(graph)` and `run(graph, trace)` | Wait through completion or failure drain. Empty graphs succeed. Sequential reuse after success or failure is supported. |
| `worker_placement()` | A borrowed view of startup records, valid while the executor exists. |

## Options and traces

For the graph in the [example](../README.md#run-a-graph), the following code selects an alternative policy and records one run.

```cpp
aether::ExecutorOptions options;
options.workers = 2;
options.placement = aether::PlacementMode::automatic;
options.policy = aether::SchedulingPolicy::contention_v2;
aether::Executor workers(options);
aether::RunTrace trace;
workers.run(graph, trace);
```

For `explicit_cpus` supply exactly one distinct, nonnegative ID per worker in `options.cpus`. IDs outside a known allowed mask are rejected. Other placement modes reject a nonempty CPU list. Check the returned status even when placement was requested. The [scheduler](scheduling.md) discounts unavailable relationships.

Each accepted traced run clears the output. Task rows use insertion indices. They record readiness, reservation, claim, callback start and end, completion order, worker, score components and bypass counts. Times use nanoseconds relative to the run origin. Negative times and CPU IDs indicate missing observations. `no_trace_index` marks absent indices. A failed run can report more assignments than claims. Completed counts successful returns, failed counts throws and skipped counts unclaimed tasks.

## Caller obligations

Keep the graph, pool, storage reached through captures and optional trace alive throughout the call. Give the runtime exclusive access to the trace until return or throw. Retain a stable address for the [image pipeline](../examples/image_pipeline.hpp) while its graph exists. Reusing a graph repeats its callables with their current captured state.

Concurrent admission on a busy graph or executor raises `std::logic_error`. Avoid recursive executor calls from tasks. On `TaskExecutionError` inspect `task_index()` and use `std::rethrow_exception(error.cause())` to recover the first recorded cause. The caller is responsible for partial side effects. [Failure and publication](architecture.md#failure-and-lifetime)
