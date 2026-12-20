#pragma once

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <mutex>
#include <thread>
#include <vector>

namespace http_server
{

struct ExecutorSnapshot
{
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
};

// Bounded thread pool isolating application-level request handlers from IOCP
// completion worker threads. When the queue is full, try_submit() returns false
// immediately so callers can apply backpressure (e.g., HTTP 503).
class TaskExecutor
{
public:
    using Task = std::function<void()>;

    explicit TaskExecutor(std::size_t worker_count, std::size_t queue_capacity);
    ~TaskExecutor();

    TaskExecutor(const TaskExecutor&) = delete;
    TaskExecutor& operator=(const TaskExecutor&) = delete;

    // Non-blocking submission. Returns false if shutting down or queue is full.
    bool try_submit(Task task);

    // Stops accepting new tasks, optionally drops queued tasks (marking them
    // canceled), wakes all workers, and joins them. Safe to call multiple times.
    void stop(bool drain_queued = false);

    ExecutorSnapshot snapshot() const noexcept;
    std::size_t worker_count() const noexcept;
    std::size_t queue_capacity() const noexcept;

private:
    struct QueuedTask
    {
        Task fn;
        std::chrono::steady_clock::time_point enqueued_at;
    };

    void worker_loop() noexcept;

    std::size_t worker_count_{0};
    std::size_t queue_capacity_{0};
    mutable std::mutex mutex_;
    std::condition_variable cv_;
    std::deque<QueuedTask> queue_;
    std::vector<std::thread> workers_;
    bool stopping_{false};
    bool drain_queued_{false};

    std::atomic<std::size_t> active_workers_{0};
    std::atomic<std::uint64_t> submitted_tasks_{0};
    std::atomic<std::uint64_t> completed_tasks_{0};
    std::atomic<std::uint64_t> rejected_tasks_{0};
    std::atomic<std::uint64_t> canceled_tasks_{0};
    std::atomic<std::uint64_t> total_queue_wait_us_{0};
    std::atomic<std::uint64_t> total_task_duration_us_{0};
};

}
