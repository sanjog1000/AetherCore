# Execution architecture

The [builder](../src/runtime/task_graph.cpp) creates a graph once. The [executor](../src/runtime/executor.cpp) allocates run state for each synchronous submission and keeps the worker threads between calls.

## From declaration to completion

1. Each builder issues handles scoped to its identity. An edge adds a successor to its source and increments the destination's predecessor count. Validation checks duplicate edges and removes ready vertices iteratively to detect cycles.
2. Building consumes the definition. The graph owns its callables, successor lists, counts and hints. Captures by reference still refer to application storage.
3. A graph admission flag rejects concurrent use, including submission through different pools. A pool mutex and active-run pointer protect executor admission. On an accepted nonempty graph, the caller copies predecessor counts and queues zero-count tasks in insertion order.
4. FIFO workers claim from the head. Other policies reserve an eligible task in a specific idle worker's slot, then wake that worker. Reservation and claim are distinct events. The worker claims under the pool mutex and invokes the callback after unlocking.
5. A successful completion under the mutex releases the worker and updates policy history. Each outgoing edge decrements its successor's count. Only the last successful predecessor makes that successor ready. The final completion wakes the caller.

The producer writes before reacquiring and releasing the mutex at completion. A successor acquires the mutex to claim its work. The mutex orders the intervening completions too, so ordinary writes along predecessor edges are visible to the successor. The caller reacquires it before returning. Unordered tasks still need disjoint data or their own synchronization.

## Failure and lifetime

The first exception recorded while holding the mutex wins. A callback can throw while other workers are claiming tasks. Claims already made are allowed to finish, including callbacks that have yet to enter user code. Unclaimed reservations cannot start after the failure is recorded. No new successors are published on the failed path. The run stays alive through cleanup of competing exceptions. Once in-flight work drains, the active pointer is cleared and the caller receives the task index and original exception.

There is no rollback of application writes. An unbounded callback can prevent the synchronous wait from ending. Use a new run only after restoring any application state it requires. Destruction signals waiting workers and joins the pool. The application must keep the executor alive until the call finishes.

## Placement and observability

At startup the pool waits for every worker to report its requested pin, status and optional observed CPU. Placement uses the [platform discovery code](../src/environment.cpp) and [CPU planner](../src/runtime/scheduling.cpp). Unpinned execution skips topology discovery for placement. The heuristic policies precompute worker relationships for the lifetime of the pool. Histories and active pressure belong to individual runs.

[Scheduling rules](scheduling.md) determine eligible reservations. [API contracts](api.md) cover trace storage, captures and reuse. See the [runtime tests](../tests/runtime_tests.cpp) for publication, exactly-once joins, overlap and failure cases.
