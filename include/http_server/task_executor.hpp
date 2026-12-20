#pragma once

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <mutex>
#include <stop_token>
#include <thread>
#include <vector>

namespace http_server
{

enum class ExecutorState : std::uint8_t
{
    Running,
    Draining,
    Cancelling,
    Stopped
};

struct ExecutorSnapshot
{
    ExecutorState state{ExecutorState::Running};
    std::size_t worker_count{0};
    std::size_t active_workers{0};
    std::size_t queue_size{0};
    std::size_t queue_capacity{0};
    std::uint64_t submitted_tasks{0};
    std::uint64_t completed_tasks{0};
    std::uint64_t rejected_tasks{0};
    std::uint64_t canceled_tasks{0};
    std::uint64_t avg_queue_wait_us{0};
    std::uint64_t avg_task_duration_us{0};
    bool shutdown_timed_out{false};
};

// Bounded thread pool isolating application-level request handlers from IOCP
// completion worker threads. Supports cooperative cancellation via C++20
// std::stop_token and explicit backpressure when the queue is full.
class TaskExecutor
{
public:
    using Task = std::function<void()>;
    using CancellableTask = std::function<void(std::stop_token)>;

    explicit TaskExecutor(std::size_t worker_count, std::size_t queue_capacity);
    ~TaskExecutor();

    TaskExecutor(const TaskExecutor&) = delete;
    TaskExecutor& operator=(const TaskExecutor&) = delete;

    // Non-blocking submission. Returns false if shutting down or queue is full.
    bool try_submit(Task task);
    bool try_submit_cancellable(CancellableTask task);

    // Stops accepting new tasks, requests cooperative cancellation via
    // std::stop_source, optionally drops queued tasks, waits up to grace_period
    // for active handlers to finish (recording shutdown_timed_out if exceeded),
    // and safely joins all workers. Never detaches running workers.
    void stop(
        bool drain_queued = false,
        std::chrono::milliseconds grace_period = std::chrono::milliseconds(5000));

    ExecutorState state() const noexcept;
    std::stop_token stop_token() const noexcept;
    ExecutorSnapshot snapshot() const noexcept;
    std::size_t worker_count() const noexcept;
    std::size_t queue_capacity() const noexcept;

private:
    struct QueuedTask
    {
        CancellableTask fn;
        std::chrono::steady_clock::time_point enqueued_at;
    };

    void worker_loop() noexcept;

    std::size_t worker_count_{0};
    std::size_t queue_capacity_{0};
    mutable std::mutex mutex_;
    std::condition_variable cv_;
    std::condition_variable idle_cv_;
    std::deque<QueuedTask> queue_;
    std::vector<std::thread> workers_;
    std::stop_source stop_source_;
    ExecutorState state_{ExecutorState::Running};
    bool stopping_{false};
    bool drain_queued_{false};
    bool shutdown_timed_out_{false};

    std::atomic<std::size_t> active_workers_{0};
    std::atomic<std::uint64_t> submitted_tasks_{0};
    std::atomic<std::uint64_t> completed_tasks_{0};
    std::atomic<std::uint64_t> rejected_tasks_{0};
    std::atomic<std::uint64_t> canceled_tasks_{0};
    std::atomic<std::uint64_t> total_queue_wait_us_{0};
    std::atomic<std::uint64_t> total_task_duration_us_{0};
};

}
