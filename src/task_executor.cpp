#include "http_server/task_executor.hpp"

#include <exception>
#include <iostream>
#include <stdexcept>
#include <utility>

namespace http_server
{

TaskExecutor::TaskExecutor(std::size_t worker_count, std::size_t queue_capacity)
    : worker_count_(worker_count),
      queue_capacity_(queue_capacity)
{
    if (worker_count_ == 0 || queue_capacity_ == 0)
    {
        throw std::invalid_argument("TaskExecutor worker_count and queue_capacity must be positive.");
    }
    if (worker_count_ > 256)
    {
        throw std::invalid_argument("TaskExecutor worker_count exceeds sane bound (256).");
    }

    workers_.reserve(worker_count_);
    try
    {
        for (std::size_t i = 0; i < worker_count_; ++i)
        {
            workers_.emplace_back([this] { worker_loop(); });
        }
    }
    catch (...)
    {
        stop(false);
        throw;
    }
}

TaskExecutor::~TaskExecutor()
{
    stop(false);
}

bool TaskExecutor::try_submit(Task task)
{
    if (!task)
    {
        return false;
    }
    return try_submit_cancellable([fn = std::move(task)](std::stop_token) mutable
    {
        fn();
    });
}

bool TaskExecutor::try_submit_cancellable(CancellableTask task)
{
    if (!task)
    {
        return false;
    }

    {
        std::lock_guard lock(mutex_);
        if (stopping_ || queue_.size() >= queue_capacity_)
        {
            rejected_tasks_.fetch_add(1, std::memory_order_relaxed);
            return false;
        }
        queue_.push_back(QueuedTask{std::move(task), std::chrono::steady_clock::now()});
        submitted_tasks_.fetch_add(1, std::memory_order_relaxed);
    }
    cv_.notify_one();
    return true;
}

void TaskExecutor::stop(bool drain_queued, std::chrono::milliseconds grace_period)
{
    std::vector<std::thread> to_join;
    std::deque<QueuedTask> dropped;
    {
        std::lock_guard lock(mutex_);
        if (!stopping_)
        {
            stopping_ = true;
            drain_queued_ = drain_queued;
            state_ = drain_queued ? ExecutorState::Draining : ExecutorState::Cancelling;
            if (!drain_queued_)
            {
                dropped.swap(queue_);
            }
        }
        to_join.swap(workers_);
    }

    stop_source_.request_stop();

    if (!dropped.empty())
    {
        canceled_tasks_.fetch_add(dropped.size(), std::memory_order_relaxed);
    }
    dropped.clear();

    cv_.notify_all();

    if (grace_period.count() > 0 && active_workers_.load(std::memory_order_acquire) > 0)
    {
        std::unique_lock lock(mutex_);
        const bool drained = idle_cv_.wait_for(
            lock,
            grace_period,
            [this] { return active_workers_.load(std::memory_order_acquire) == 0 && (drain_queued_ ? queue_.empty() : true); });
        if (!drained)
        {
            shutdown_timed_out_ = true;
            std::cerr << "TaskExecutor shutdown grace period (" << grace_period.count()
                      << " ms) elapsed with " << active_workers_.load(std::memory_order_relaxed)
                      << " active worker(s); waiting safely for join.\n";
        }
    }

    for (auto& worker : to_join)
    {
        if (worker.joinable())
        {
            worker.join();
        }
    }

    {
        std::lock_guard lock(mutex_);
        state_ = ExecutorState::Stopped;
    }
}

ExecutorState TaskExecutor::state() const noexcept
{
    std::lock_guard lock(mutex_);
    return state_;
}

std::stop_token TaskExecutor::stop_token() const noexcept
{
    return stop_source_.get_token();
}

ExecutorSnapshot TaskExecutor::snapshot() const noexcept
{
    ExecutorSnapshot snap;
    snap.worker_count = worker_count_;
    snap.queue_capacity = queue_capacity_;
    snap.active_workers = active_workers_.load(std::memory_order_relaxed);
    snap.submitted_tasks = submitted_tasks_.load(std::memory_order_relaxed);
    snap.completed_tasks = completed_tasks_.load(std::memory_order_relaxed);
    snap.rejected_tasks = rejected_tasks_.load(std::memory_order_relaxed);
    snap.canceled_tasks = canceled_tasks_.load(std::memory_order_relaxed);
    {
        std::lock_guard lock(mutex_);
        snap.state = state_;
        snap.queue_size = queue_.size();
        snap.shutdown_timed_out = shutdown_timed_out_;
    }
    if (snap.completed_tasks > 0)
    {
        snap.avg_queue_wait_us = total_queue_wait_us_.load(std::memory_order_relaxed) / snap.completed_tasks;
        snap.avg_task_duration_us = total_task_duration_us_.load(std::memory_order_relaxed) / snap.completed_tasks;
    }
    return snap;
}

std::size_t TaskExecutor::worker_count() const noexcept
{
    return worker_count_;
}

std::size_t TaskExecutor::queue_capacity() const noexcept
{
    return queue_capacity_;
}

void TaskExecutor::worker_loop() noexcept
{
    const auto token = stop_source_.get_token();
    for (;;)
    {
        QueuedTask item;
        {
            std::unique_lock lock(mutex_);
            cv_.wait(lock, [this] { return !queue_.empty() || stopping_; });
            if (queue_.empty())
            {
                return;
            }
            if (stopping_ && !drain_queued_)
            {
                return;
            }
            item = std::move(queue_.front());
            queue_.pop_front();
        }

        const auto started = std::chrono::steady_clock::now();
        const auto wait_us = static_cast<std::uint64_t>(
            std::chrono::duration_cast<std::chrono::microseconds>(
                started - item.enqueued_at).count());
        total_queue_wait_us_.fetch_add(wait_us, std::memory_order_relaxed);

        active_workers_.fetch_add(1, std::memory_order_acq_rel);
        try
        {
            item.fn(token);
        }
        catch (const std::exception& exception)
        {
            std::cerr << "TaskExecutor task threw: " << exception.what() << '\n';
        }
        catch (...)
        {
            std::cerr << "TaskExecutor task threw an unknown exception.\n";
        }
        const auto remaining_active = active_workers_.fetch_sub(1, std::memory_order_acq_rel) - 1;
        if (remaining_active == 0)
        {
            idle_cv_.notify_all();
        }

        const auto duration_us = static_cast<std::uint64_t>(
            std::chrono::duration_cast<std::chrono::microseconds>(
                std::chrono::steady_clock::now() - started).count());
        total_task_duration_us_.fetch_add(duration_us, std::memory_order_relaxed);
        completed_tasks_.fetch_add(1, std::memory_order_relaxed);
    }
}

}
