#include "log_io_queue.h"

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <mutex>

#ifndef _WIN32
#include <pthread.h>
#include <signal.h>
#endif

namespace pm_tiny {

#ifndef _WIN32
namespace {
class block_signals_during_thread_creation {
public:
    block_signals_during_thread_creation() {
        sigset_t signals;
        sigfillset(&signals);
        active_ = pthread_sigmask(SIG_BLOCK, &signals, &previous_) == 0;
    }
    ~block_signals_during_thread_creation() {
        if (active_) pthread_sigmask(SIG_SETMASK, &previous_, nullptr);
    }
private:
    sigset_t previous_{};
    bool active_ = false;
};
} // namespace
#endif

struct log_io_queue::state {
    struct job {
        std::shared_ptr<producer> owner;
        std::size_t charge;
        std::function<void()> write;
    };
    state(std::size_t total, std::size_t per_producer) : total_limit(total), producer_limit(per_producer) {}
    const std::size_t total_limit;
    const std::size_t producer_limit;
    std::mutex mutex;
    std::condition_variable changed;
    std::deque<job> jobs;
    std::size_t pending = 0;
    bool stopping = false;
    bool done = false;
};

log_io_queue::log_io_queue(std::size_t total_limit, std::size_t producer_limit)
    : state_(std::make_shared<state>(total_limit, producer_limit)) {
#ifndef _WIN32
    block_signals_during_thread_creation signal_mask;
#endif
    worker_ = std::thread([queue = state_]() {
        std::unique_lock<std::mutex> lock(queue->mutex);
        for (;;) {
            queue->changed.wait(lock, [&] { return queue->stopping || !queue->jobs.empty(); });
            if (queue->jobs.empty()) break;
            auto job = std::move(queue->jobs.front());
            queue->jobs.pop_front();
            lock.unlock();
            try { job.write(); } catch (...) {}
            job.write = {};
            lock.lock();
            queue->pending -= job.charge;
            job.owner->pending -= job.charge;
        }
        queue->done = true;
        queue->changed.notify_all();
    });
}

log_io_queue::~log_io_queue() {
    std::unique_lock<std::mutex> lock(state_->mutex);
    state_->stopping = true;
    state_->changed.notify_all();
    if (state_->changed.wait_for(lock, std::chrono::seconds(2), [&] { return state_->done; })) {
        lock.unlock();
        worker_.join();
    } else {
        // A blocked filesystem or console cannot hold daemon shutdown indefinitely.
        // Jobs own their sink state, so the in-flight write may safely finish on its own.
        auto discarded = std::move(state_->jobs);
        lock.unlock();
        worker_.detach();
    }
}

bool log_io_queue::submit(const std::shared_ptr<producer> &owner, std::size_t bytes,
                           std::function<void()> write) {
    std::lock_guard<std::mutex> lock(state_->mutex);
    constexpr std::size_t job_overhead = 256;
    const auto available = std::min(state_->total_limit - state_->pending,
                                    state_->producer_limit - owner->pending);
    if (state_->stopping || available < job_overhead || bytes > available - job_overhead) return false;
    const auto charge = bytes + job_overhead;
    state_->jobs.push_back({owner, charge, std::move(write)});
    state_->pending += charge;
    owner->pending += charge;
    state_->changed.notify_one();
    return true;
}

} // namespace pm_tiny
