#pragma once

#include <cstddef>
#include <functional>
#include <memory>
#include <thread>

namespace pm_tiny {

// A single worker preserves submission order for a sink. Producers never wait for I/O.
class log_io_queue {
public:
    struct producer {
        std::size_t pending = 0; // Protected by the queue mutex.
    };

    log_io_queue(std::size_t total_limit, std::size_t producer_limit);
    ~log_io_queue();
    bool submit(const std::shared_ptr<producer> &owner, std::size_t bytes, std::function<void()> write);

private:
    struct state;
    std::shared_ptr<state> state_;
    std::thread worker_;
};

} // namespace pm_tiny
