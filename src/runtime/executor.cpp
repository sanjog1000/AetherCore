#include "aether/executor.hpp"
#include "scheduling.hpp"

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <utility>

namespace aether {

TaskExecutionError::TaskExecutionError(std::size_t task_index, std::exception_ptr cause) noexcept
    : task_index_(task_index), cause_(std::move(cause)) {}

const char* TaskExecutionError::what() const noexcept {
    return "a task threw during graph execution";
}

struct Executor::State {
    using Clock = std::chrono::steady_clock;

    explicit State(ExecutorOptions requested)
        : options(std::move(requested)), places(checked_count(options)),
          worker_work(options.policy != SchedulingPolicy::fifo ? options.workers : 0) {
        const auto env = options.placement == PlacementMode::unpinned ? Environment{} : discover();
        const auto cpus = detail::plan_cpus(options, env);
        workers.reserve(options.workers);
        try {
            for (std::size_t i = 0; i < options.workers; ++i) {
                workers.emplace_back([this, i, cpu = cpus[i]] { worker_loop(i, cpu); });
            }
            {
                std::unique_lock lock(mutex);
                done.wait(lock, [&] { return started == options.workers; });
                if (startup_error) {
                    std::rethrow_exception(startup_error);
                }
            }
            if (reserved_dispatch()) {
                weights = detail::cache_weights(env, places);
                has_pin = std::any_of(weights.begin(), weights.end(), [](unsigned value) { return value == 4; });
                if (contention()) {
                    links = detail::pressure_links(env, places, weights);
                    for (const auto link : links) {
                        has_compute_links = has_compute_links || link.compute != 0;
                        has_memory_links = has_memory_links || link.memory != 0;
                    }
                }
            }
        } catch (...) {
            stop_workers();
            throw;
        }
    }

    ~State() { stop_workers(); }

    void run(const TaskGraph& graph, RunTrace* trace) {
        std::unique_lock lock(mutex);
        if (active) {
            throw std::logic_error("executor already has an active run");
        }
        if (trace) {
            *trace = {};
        }
        if (graph.size() == 0) {
            return;
        }

        const bool reuse = has_pin && (!contention() || options.contention.region_reuse);
        Run run(graph, trace, options.workers, reserved_dispatch(), reuse,
                (has_compute_links || has_memory_links) && (options.contention.sharing || trace));
        active = &run;
        if (reserved_dispatch()) {
            assign(run, no_trace_index);
        } else {
            notify_fifo(run.ready.size());
        }
        done.wait(lock, [&] {
            return run.failure ? run.running == 0 : run.completed == graph.size();
        });
        active = nullptr;

        if (trace) {
            trace->skipped = trace->submitted - trace->claimed;
        }
        lock.unlock();
        if (run.failure) {
            throw TaskExecutionError(run.failed_index, std::move(run.failure));
        }
    }

    const ExecutorOptions options;
    std::vector<WorkerPlacement> places;

private:
    struct Slot {
        bool occupied = false;
        std::size_t assigned = no_trace_index;
    };

    struct Run {
        Run(const TaskGraph& definition, RunTrace* output, std::size_t workers, bool reserve, bool reuse,
            bool track_pressure)
            : graph(definition), trace(output), slots(reserve || trace ? workers : 0), free_workers(workers) {
            if (trace) {
                origin = Clock::now();
                trace->tasks.resize(graph.size());
                trace->submitted = graph.size();
            }
            if (reserve) {
                bypasses.resize(graph.size());
            }
            if (track_pressure) {
                exposure.resize(workers);
            }
            pending.reserve(graph.size());
            // At most one enqueue per task. Dispatch and completion allocate nothing.
            ready.reserve(graph.size());
            bool has_regions = false;
            for (std::size_t index = 0; index < graph.size(); ++index) {
                const auto& node = graph.nodes_[index];
                has_regions = has_regions || !node.regions.empty();
                if (trace) {
                    trace->tasks[index].hint_count = node.regions.size();
                    trace->tasks[index].task_cost = node.cost;
                }
                pending.push_back(node.predecessors);
                if (pending.back() == 0) {
                    make_ready(index);
                }
            }
            if (reserve && reuse && has_regions) {
                history.emplace();
            }
        }

        std::int64_t now() const {
            return std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - origin).count();
        }

        void make_ready(std::size_t index, std::size_t by_task = no_trace_index,
                        std::size_t by_worker = no_trace_index) {
            ready.push_back(index);
            if (trace) {
                auto& row = trace->tasks[index];
                row.ready_order = ++trace->made_ready;
                row.ready_by_task = by_task;
                row.ready_by_worker = by_worker;
                row.ready_ns = now();
            }
        }

        const TaskGraph& graph;
        RunTrace* const trace;
        Clock::time_point origin{};
        std::vector<std::size_t> pending;
        std::vector<std::size_t> ready;
        std::vector<Slot> slots;
        std::vector<unsigned char> bypasses;
        std::optional<detail::History> history;
        std::vector<detail::PressureExposure> exposure;
        std::size_t active_pressure = 0;
        std::size_t free_workers;
        std::size_t head = 0;
        std::size_t running = 0;
        std::size_t completed = 0;
        std::exception_ptr failure;
        std::size_t failed_index = 0;
    };

    static std::size_t checked_count(const ExecutorOptions& options) {
        if (options.workers == 0 || options.workers > Executor::max_workers) {
            throw std::invalid_argument("worker count must be in the range [1, 256]");
        }
        if (options.policy != SchedulingPolicy::fifo && options.policy != SchedulingPolicy::locality &&
            options.policy != SchedulingPolicy::contention && options.policy != SchedulingPolicy::contention_v2) {
            throw std::invalid_argument("invalid scheduling policy");
        }
        if (options.placement != PlacementMode::unpinned && options.placement != PlacementMode::automatic &&
            options.placement != PlacementMode::explicit_cpus) {
            throw std::invalid_argument("invalid placement mode");
        }
        if (options.contention.max_bypasses > detail::max_bypasses) {
            throw std::invalid_argument("contention bypass limit must be from 0 to 4");
        }
        return options.workers;
    }

    bool reserved_dispatch() const noexcept { return options.policy != SchedulingPolicy::fifo; }
    bool contention() const noexcept {
        return options.policy == SchedulingPolicy::contention || options.policy == SchedulingPolicy::contention_v2;
    }

    void stop_workers() {
        {
            std::lock_guard lock(mutex);
            stopping = true;
        }
        fifo_work.notify_all();
        for (auto& cv : worker_work) {
            cv.notify_one();
        }
        for (auto& worker : workers) {
            worker.join();
        }
    }

    void notify_fifo(std::size_t count) {
        if (count == 1) {
            fifo_work.notify_one();
        } else if (count > 1) {
            fifo_work.notify_all();
        }
    }

    bool pinned(std::size_t worker) const {
        return weights[worker * options.workers + worker] != 0;
    }

    void record_assignment(Run& run, std::size_t index, std::size_t worker, std::size_t offset,
                           DispatchReason reason, unsigned score, std::int64_t began) {
        auto& row = run.trace->tasks[index];
        row.dispatch_order = ++run.trace->assigned;
        row.assigned_worker = worker;
        row.reason = reason;
        row.score = score;
        row.queue_offset = offset;
        row.bypassed = reserved_dispatch() ? run.bypasses[index] : 0;
        row.ready_queue_size = run.ready.size() - run.head + (reserved_dispatch() ? 0 : 1);
        row.completed_at_assignment = run.completed;
        for (std::size_t i = 0; i < run.slots.size(); ++i) {
            if (!run.slots[i].occupied) {
                row.eligible_workers[i / 64] |= std::uint64_t{1} << (i % 64);
            }
        }
        row.assigned_ns = run.now();
        row.decision_ns = row.assigned_ns - began;
    }

    struct Candidate {
        std::size_t position;
        std::size_t worker;
        unsigned reuse = 0;
        unsigned queue_work = 0;
        unsigned queue_penalty = 0;
        detail::PressureScore pressure;
        unsigned pressure_penalty = 0;
        int net = 0;
    };

    Candidate evaluate(const Run& run, std::size_t position, std::size_t worker) const {
        const auto& node = run.graph.nodes_[run.ready[position]];
        Candidate candidate{position, worker, 0, 0, 0, {}, 0, 0};
        if (run.history && run.history->has_records() && pinned(worker)) {
            candidate.reuse = run.history->score(worker, node.regions, weights, options.workers).points;
        }
        const auto work = node.cost.work_units == 0 ? 2 : node.cost.work_units;
        candidate.queue_work = static_cast<unsigned>(position - run.head) * work;
        candidate.queue_penalty = options.contention.queue_delay ? 4 * candidate.queue_work : 0;
        if (!run.exposure.empty() && run.active_pressure != 0) {
            candidate.pressure = detail::pressure_score(run.exposure[worker], node.cost.pressure);
            candidate.pressure_penalty = options.contention.sharing ? candidate.pressure.points : 0;
        }
        candidate.net = static_cast<int>(candidate.reuse) - static_cast<int>(candidate.queue_penalty) -
                        static_cast<int>(candidate.pressure_penalty);
        return candidate;
    }

    Candidate choose_contention(Run& run, std::size_t first_idle, std::int64_t began) {
        auto best = evaluate(run, run.head, first_idle);
        bool scored = false;
        bool guard = false;
        int blocked_score = std::numeric_limits<int>::min();
        // With no possible reuse or pressure, positive offsets can only tie
        // or lose to the head. Skip the search on this common path.
        if ((run.history && run.history->has_records()) ||
            (options.contention.sharing && run.active_pressure != 0)) {
            const auto limit = run.head + std::min(detail::lookahead, run.ready.size() - run.head);
            for (auto position = run.head; position < limit; ++position) {
                for (std::size_t worker = first_idle; worker < options.workers; ++worker) {
                    if (run.slots[worker].occupied) {
                        continue;
                    }
                    const auto candidate = evaluate(run, position, worker);
                    if (guard) {
                        blocked_score = std::max(blocked_score, candidate.net);
                    } else {
                        scored = scored || candidate.reuse || candidate.pressure_penalty || candidate.queue_penalty;
                        if (candidate.net > best.net) {
                            best = candidate;
                        }
                    }
                }
                if (run.bypasses[run.ready[position]] == options.contention.max_bypasses) {
                    if (!run.trace) {
                        break;
                    }
                    guard = true;
                }
            }
        }
        if (run.trace) {
            const bool overridden = blocked_score > best.net;
            const auto reason = overridden ? DispatchReason::contention_guard :
                                scored ? DispatchReason::contention_scored : DispatchReason::contention_fallback;
            const auto task = run.ready[best.position];
            auto& row = run.trace->tasks[task];
            row.estimated_queue_work = best.queue_work;
            row.queue_penalty = best.queue_penalty;
            row.estimated_pressure_points = best.pressure.points;
            row.pressure_penalty = best.pressure_penalty;
            row.pressure_peers = best.pressure.peers;
            row.sharing_strength = best.pressure.strength;
            row.net_score = best.net;
            row.progress_override = overridden;
            record_assignment(run, task, best.worker, best.position - run.head, reason, best.reuse, began);
        }
        return best;
    }

    void update_pressure(Run& run, std::size_t worker, std::size_t task, bool reserve) {
        const auto type = run.graph.nodes_[task].cost.pressure;
        if (run.exposure.empty() || type == TaskPressure::unknown) {
            return;
        }
        // Without a link for this class, the task cannot affect any candidate's sharing score.
        if (options.policy == SchedulingPolicy::contention_v2 &&
            ((type == TaskPressure::compute && !has_compute_links) ||
             (type == TaskPressure::memory && !has_memory_links))) {
            return;
        }
        if (reserve) {
            ++run.active_pressure;
        } else {
            --run.active_pressure;
        }
        for (std::size_t peer = 0; peer < options.workers; ++peer) {
            run.exposure[peer].update(type, links[worker * options.workers + peer], reserve);
        }
    }

    void assign(Run& run, std::size_t completing_worker) {
        while (run.free_workers != 0 && run.head < run.ready.size()) {
            const auto began = run.trace ? run.now() : 0;
            auto position = run.head;
            std::size_t worker = 0;
            while (run.slots[worker].occupied) {
                ++worker;
            }
            detail::Score best;
            if (contention()) {
                const auto selected = choose_contention(run, worker, began);
                position = selected.position;
                worker = selected.worker;
            } else if (run.history && run.history->has_records()) {
                const auto limit = run.head + std::min(detail::lookahead, run.ready.size() - run.head);
                for (auto i = run.head; i < limit; ++i) {
                    const auto task = run.ready[i];
                    const auto& regions = run.graph.nodes_[task].regions;
                    if (!regions.empty()) {
                        for (std::size_t j = 0; j < options.workers; ++j) {
                            if (run.slots[j].occupied || !pinned(j)) {
                                continue;
                            }
                            const auto score = run.history->score(j, regions, weights, options.workers);
                            if (score.points > best.points) {
                                best = score;
                                position = i;
                                worker = j;
                            }
                        }
                    }
                    // A task at its bypass limit is eligible, but marks the end of the window.
                    if (run.bypasses[task] == detail::max_bypasses) {
                        break;
                    }
                }
            }
            const auto index = run.ready[position];
            if (run.trace && !contention()) {
                DispatchReason reason;
                if (best.points != 0) {
                    reason = best.same_worker ? DispatchReason::same_worker : DispatchReason::shared_cache;
                } else if (run.graph.nodes_[index].regions.empty()) {
                    reason = DispatchReason::no_hints;
                } else {
                    bool eligible_pin = false;
                    for (std::size_t i = 0; i < run.slots.size(); ++i) {
                        eligible_pin = eligible_pin || (!run.slots[i].occupied && pinned(i));
                    }
                    reason = eligible_pin ? DispatchReason::no_recent_match : DispatchReason::no_eligible_pin;
                }
                record_assignment(run, index, worker, position - run.head, reason, best.points, began);
            }

            for (auto i = position; i > run.head; --i) {
                run.ready[i] = run.ready[i - 1];
                ++run.bypasses[run.ready[i]];
            }
            ++run.head;
            --run.free_workers;
            run.slots[worker] = {true, index};
            if (contention()) {
                update_pressure(run, worker, index, true);
            }
            if (worker != completing_worker) {
                worker_work[worker].notify_one();
            }
        }
    }

    void worker_loop(std::size_t worker, std::optional<int> cpu) {
        std::exception_ptr worker_startup_error;
        try {
            auto pin = pin_thread("worker", cpu);
            places[worker] = {pin.requested, std::move(pin.status), std::move(pin.detail),
                              detail::observed_cpu()};
        } catch (...) {
            worker_startup_error = std::current_exception();
        }

        std::unique_lock lock(mutex);
        if (worker_startup_error && !startup_error) {
            startup_error = std::move(worker_startup_error);
        }
        ++started;
        done.notify_one();

        auto& work = reserved_dispatch() ? worker_work[worker] : fifo_work;
        for (;;) {
            work.wait(lock, [&] {
                return stopping || (active && !active->failure &&
                    (reserved_dispatch() ? active->slots[worker].assigned != no_trace_index
                                : active->head < active->ready.size()));
            });
            if (stopping) {
                return;
            }

            auto& run = *active;
            std::size_t index;
            if (reserved_dispatch()) {
                index = std::exchange(run.slots[worker].assigned, no_trace_index);
            } else {
                const auto began = run.trace ? run.now() : 0;
                index = run.ready[run.head++];
                if (run.trace) {
                    record_assignment(run, index, worker, 0, DispatchReason::fifo, 0, began);
                    run.slots[worker].occupied = true;
                }
            }
            TaskTrace* row = nullptr;
            if (run.trace) {
                row = &run.trace->tasks[index];
                row->executing_worker = worker;
                row->claim_ns = run.now();
                ++run.trace->claimed;
            }
            ++run.running;
            lock.unlock();

            if (row) {
                row->start_cpu = detail::observed_cpu().value_or(-1);
                row->start_ns = run.now();
            }
            std::exception_ptr error;
            try {
                run.graph.nodes_[index].callable();
            } catch (...) {
                error = std::current_exception();
            }
            if (row) {
                row->end_ns = run.now();
                row->end_cpu = detail::observed_cpu().value_or(-1);
                row->threw = static_cast<bool>(error);
                row->succeeded = !error;
            }

            lock.lock();
            if (row) {
                if (row->threw) {
                    ++run.trace->failed;
                } else {
                    ++run.trace->completed;
                }
                row->completion_order = run.trace->completed + run.trace->failed;
            }
            if (error) {
                if (!run.failure) {
                    run.failure = std::move(error);
                    run.failed_index = index;
                } else {
                    // Keep this task in flight during exception cleanup outside the lock.
                    lock.unlock();
                    error = {};
                    lock.lock();
                }
            }
            --run.running;
            if (run.failure) {
                if (run.running == 0) {
                    done.notify_one();
                }
                continue;
            }
            if (!run.slots.empty()) {
                run.slots[worker].occupied = false;
            }
            if (reserved_dispatch()) {
                ++run.free_workers;
                if (contention()) {
                    update_pressure(run, worker, index, false);
                }
                if (run.history) {
                    run.history->completed(worker, run.graph.nodes_[index].regions, pinned(worker));
                }
            }

            ++run.completed;
            const auto previous_size = run.ready.size();
            for (const auto dependent : run.graph.nodes_[index].dependents) {
                if (--run.pending[dependent] == 0) {
                    run.make_ready(dependent, index, worker);
                }
            }
            if (run.completed == run.graph.size()) {
                done.notify_one();
            } else if (reserved_dispatch()) {
                assign(run, worker);
            } else {
                notify_fifo(run.ready.size() - previous_size);
            }
        }
    }

    // This mutex publishes predecessor writes, protects the ready queue and
    // reservations, and protects the lifetime of the active run pointer.
    std::mutex mutex;
    std::condition_variable fifo_work;
    std::condition_variable done;
    std::vector<std::condition_variable> worker_work;
    std::vector<std::thread> workers;
    std::vector<unsigned char> weights;
    std::vector<detail::PressureLink> links;
    std::exception_ptr startup_error;
    std::size_t started = 0;
    Run* active = nullptr;
    bool has_pin = false;
    bool has_compute_links = false;
    bool has_memory_links = false;
    bool stopping = false;
};

Executor::Executor(std::size_t count) : Executor(ExecutorOptions{count, SchedulingPolicy::fifo,
                                                                  PlacementMode::unpinned, {}}) {}

Executor::Executor(ExecutorOptions options) : state_(std::make_unique<State>(std::move(options))) {}

Executor::~Executor() = default;

std::size_t Executor::worker_count() const noexcept {
    return state_->options.workers;
}

std::span<const WorkerPlacement> Executor::worker_placement() const noexcept {
    return state_->places;
}

void Executor::run(const TaskGraph& graph) {
    run_impl(graph, nullptr);
}

void Executor::run(const TaskGraph& graph, RunTrace& trace) {
    run_impl(graph, &trace);
}

void Executor::run_impl(const TaskGraph& graph, RunTrace* trace) {
    if (graph.in_use_.test_and_set(std::memory_order_acquire)) {
        throw std::logic_error("task graph already has an active run");
    }
    struct ReleaseGraph {
        std::atomic_flag& in_use;
        ~ReleaseGraph() { in_use.clear(std::memory_order_release); }
    } release{graph.in_use_};
    state_->run(graph, trace);
}

}
