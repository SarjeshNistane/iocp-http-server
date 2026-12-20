#include "http_server/task_executor.hpp"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <iostream>
#include <mutex>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>

namespace
{

using http_server::TaskExecutor;

void require(bool condition, std::string_view message)
{
    if (!condition)
    {
        throw std::runtime_error(std::string(message));
    }
}

void executes_tasks_and_tracks_metrics()
{
    TaskExecutor executor(2, 16);
    std::atomic_int completed{0};
    constexpr int total = 10;

    for (int i = 0; i < total; ++i)
    {
        require(
            executor.try_submit([&completed]
            {
                completed.fetch_add(1, std::memory_order_relaxed);
            }),
            "task submission should succeed while queue has capacity");
    }

    executor.stop(true);
    require(completed.load() == total, "all queued tasks should execute when draining on stop");
    const auto snap = executor.snapshot();
    require(snap.submitted_tasks == total, "submitted_tasks should match submitted count");
    require(snap.completed_tasks == total, "completed_tasks should match completed count");
    require(snap.rejected_tasks == 0, "no tasks should have been rejected");
    require(snap.worker_count == 2, "worker_count should match configured count");
    require(snap.queue_capacity == 16, "queue_capacity should match configured capacity");
}

void enforces_bounded_queue_backpressure()
{
    TaskExecutor executor(1, 2);
    std::mutex gate_mutex;
    std::condition_variable gate_cv;
    bool release = false;
    std::atomic_bool worker_blocked{false};

    // Occupy the single worker thread.
    require(
        executor.try_submit([&]
        {
            worker_blocked.store(true, std::memory_order_release);
            std::unique_lock lock(gate_mutex);
            gate_cv.wait(lock, [&] { return release; });
        }),
        "blocking task should be accepted");

    for (int i = 0; i < 200 && !worker_blocked.load(std::memory_order_acquire); ++i)
    {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    require(worker_blocked.load(), "worker should be inside blocking task");

    // Fill the bounded queue (capacity = 2).
    require(executor.try_submit([] {}), "first queued task should fit");
    require(executor.try_submit([] {}), "second queued task should fit");
    // Third queued task must be rejected immediately.
    require(!executor.try_submit([] {}), "task beyond queue capacity must be rejected");

    const auto snap = executor.snapshot();
    require(snap.queue_size == 2, "queue_size should equal capacity while blocked");
    require(snap.rejected_tasks == 1, "rejected_tasks should record backpressure rejection");

    {
        std::lock_guard lock(gate_mutex);
        release = true;
    }
    gate_cv.notify_all();
    executor.stop(true);
}

void isolates_exceptions_and_cancels_on_stop()
{
    TaskExecutor executor(2, 8);
    std::atomic_bool ran_after_throw{false};

    require(
        executor.try_submit([] { throw std::runtime_error("intentional handler error"); }),
        "throwing task should be accepted");
    require(
        executor.try_submit([&] { ran_after_throw.store(true, std::memory_order_release); }),
        "follow-up task should be accepted");

    executor.stop(true);
    require(ran_after_throw.load(), "worker must survive exceptions and run subsequent tasks");
    require(!executor.try_submit([] {}), "submitting after stop must return false");
}

void cancels_queued_tasks_when_not_draining()
{
    TaskExecutor executor(1, 4);
    std::mutex gate_mutex;
    std::condition_variable gate_cv;
    bool release = false;
    std::atomic_bool worker_blocked{false};
    std::atomic_int ran{0};

    require(
        executor.try_submit([&]
        {
            worker_blocked.store(true, std::memory_order_release);
            std::unique_lock lock(gate_mutex);
            gate_cv.wait(lock, [&] { return release; });
        }),
        "blocking task should be accepted");
    for (int i = 0; i < 200 && !worker_blocked.load(std::memory_order_acquire); ++i)
    {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }

    require(executor.try_submit([&] { ran.fetch_add(1); }), "queued task 1 should fit");
    require(executor.try_submit([&] { ran.fetch_add(1); }), "queued task 2 should fit");

    // Release the worker shortly after initiating non-draining stop.
    std::thread releaser([&]
    {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
        std::lock_guard lock(gate_mutex);
        release = true;
        gate_cv.notify_all();
    });

    executor.stop(false);
    releaser.join();

    require(ran.load() == 0, "queued tasks should be dropped when drain_queued is false");
    require(executor.snapshot().canceled_tasks == 2, "canceled_tasks should record dropped tasks");
}

}

int main()
{
    try
    {
        executes_tasks_and_tracks_metrics();
        enforces_bounded_queue_backpressure();
        isolates_exceptions_and_cancels_on_stop();
        cancels_queued_tasks_when_not_draining();
    }
    catch (const std::exception& exception)
    {
        std::cerr << "[fail] " << exception.what() << '\n';
        return 1;
    }

    std::cout << "All TaskExecutor tests passed.\n";
    return 0;
}
