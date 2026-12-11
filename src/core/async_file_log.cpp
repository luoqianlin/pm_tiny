#include "async_file_log.h"

#include "log_io_queue.h"
#include "rotating_log_writer.h"

#include <algorithm>
#include <chrono>
#include <mutex>

namespace pm_tiny {
namespace {

log_io_queue &file_queue(file_log_kind kind) {
    constexpr std::size_t mib = 1024U * 1024U;
    if (kind == file_log_kind::events) {
        static log_io_queue events(2 * mib, 2 * mib);
        return events;
    }
    if (kind == file_log_kind::daemon) {
        static log_io_queue daemon(mib, mib);
        return daemon;
    }
    static log_io_queue programs(8 * mib, mib);
    return programs;
}

std::int64_t now_ms() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
}

} // namespace

void start_file_log_workers() {
    file_queue(file_log_kind::program);
    file_queue(file_log_kind::daemon);
    file_queue(file_log_kind::events);
}

struct async_file_log::status_state {
    std::mutex mutex;
    file_log_status result;
    bool overflow = false;
};

struct async_file_log::state {
    state(std::vector<std::string> paths_value, std::size_t max_size_value, int archive_count_value,
          file_log_kind kind_value, std::shared_ptr<status_state> status_value)
        : paths(std::move(paths_value)), max_size(max_size_value), archive_count(archive_count_value),
          kind(kind_value), writers(paths.size()), status(std::move(status_value)) {}

    const std::vector<std::string> paths;
    const std::size_t max_size;
    const int archive_count;
    const file_log_kind kind;
    std::vector<std::unique_ptr<rotating_log_writer>> writers;
    const std::shared_ptr<log_io_queue::producer> owner = std::make_shared<log_io_queue::producer>();
    const std::shared_ptr<status_state> status;

    void fail(std::uint64_t dropped, const std::string &error) {
        std::lock_guard<std::mutex> lock(status->mutex);
        status->result.health.record_failure(now_ms(), dropped, error);
        ++status->result.failures;
    }

    void enqueue(std::size_t bytes, std::function<void()> write) {
        const bool submitted = file_queue(kind).submit(owner, bytes, std::move(write));
        std::lock_guard<std::mutex> lock(status->mutex);
        status->overflow = !submitted;
        if (!submitted) {
            status->result.health.dropped_bytes += bytes;
            ++status->result.failures;
        }
    }

    bool open_missing(std::string &error) {
        bool all_open = true;
        for (std::size_t i = 0; i < paths.size(); ++i) {
            if (writers[i]) continue;
            auto writer = std::make_unique<rotating_log_writer>(paths[i], max_size, archive_count);
            std::string failure;
            if (writer->open(failure)) writers[i] = std::move(writer);
            else {
                all_open = false;
                error = std::move(failure);
            }
        }
        return all_open;
    }

    void append(std::size_t index, const std::string &data) {
        const bool durable = kind == file_log_kind::events;
        bool retry;
        {
            std::lock_guard<std::mutex> lock(status->mutex);
            retry = !status->result.health.degraded || status->result.health.retry_ready(now_ms());
        }
        const bool missing_writer = std::any_of(writers.begin(), writers.end(), [](const auto &writer) { return !writer; });
        if (retry && missing_writer) {
            std::string error;
            if (!open_missing(error)) fail(writers[index] ? 0 : data.size(), error);
            else recover();
            if (!writers[index]) return;
        }
        if (!writers[index]) {
            std::lock_guard<std::mutex> lock(status->mutex);
            status->result.health.dropped_bytes += data.size();
            ++status->result.failures;
            return;
        }
        std::string error;
        if (!writers[index]->append(data.data(), data.size(), error) ||
            (durable && !writers[index]->flush(error))) {
            writers[index].reset();
            fail(data.size(), error);
        } else if (durable) {
            recover();
        }
    }

    void recover() {
        std::lock_guard<std::mutex> lock(status->mutex);
        if (status->result.health.degraded) status->result.health.record_recovery();
    }
};

async_file_log::async_file_log(std::vector<std::string> paths, std::size_t max_size, int archive_count,
                               file_log_kind kind)
    : status_(std::make_shared<status_state>()),
      state_(std::make_shared<state>(std::move(paths), max_size, archive_count, kind, status_)) {}

bool async_file_log::open_at_startup(std::string &error) {
    if (state_->open_missing(error)) return true;
    state_->fail(0, error);
    return false;
}

void async_file_log::open() {
    state_->enqueue(0, [sink = state_]() {
        std::string error;
        if (!sink->open_missing(error)) sink->fail(0, error);
    });
}

void async_file_log::append(std::size_t stream, std::string data) {
    if (!state_ || data.empty() || stream >= state_->paths.size()) return;
    const auto size = data.size();
    state_->enqueue(size, [sink = state_, stream, data = std::move(data)]() { sink->append(stream, data); });
}

void async_file_log::finish() {
    auto sink = std::move(state_);
    if (!sink) return;
    // Pending writes retain the sink until the last job, including when the queue is full.
    file_queue(sink->kind).submit(sink->owner, 0, [sink]() {
        for (auto &writer : sink->writers) {
#ifdef _WIN32
            std::string error;
            if (writer && !writer->flush(error)) sink->fail(0, error);
#endif
            writer.reset();
        }
    });
}

file_log_status async_file_log::status() const {
    std::lock_guard<std::mutex> lock(status_->mutex);
    auto result = status_->result;
    if (result.health.degraded)
        result.retry_remaining_ms = std::max<std::int64_t>(0, result.health.retry_due_ms - now_ms());
    if (status_->overflow) {
        result.health.degraded = true;
        result.health.last_error = "Log write queue is full";
    }
    return result;
}

} // namespace pm_tiny
