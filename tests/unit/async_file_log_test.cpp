#include "async_file_log.h"
#include "log_io_queue.h"

#include <chrono>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <string>
#include <thread>
#include <vector>

#ifndef _WIN32
#include <unistd.h>
#else
#include <windows.h>
#endif

namespace {

void require(bool condition, const char *message) {
    if (condition) return;
    std::fprintf(stderr, "async_file_log_test failure: %s\n", message);
    std::exit(1);
}

std::string path() {
#ifdef _WIN32
    return std::string("pm_tiny_async_log_") + std::to_string(GetCurrentProcessId()) + ".log";
#else
    return std::string("/tmp/pm_tiny_async_log_") + std::to_string(getpid()) + ".log";
#endif
}

} // namespace

int main() {
    const auto file = path();
    std::remove(file.c_str());
    {
        pm_tiny::async_file_log sink({file}, 1024 * 1024, 1);
        sink.open();
        sink.append(0, "first\n");
        sink.append(0, "second\n");
        sink.finish();
    }
    std::string content;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    do {
        std::ifstream input(file, std::ios::binary);
        content.assign(std::istreambuf_iterator<char>(input), {});
        if (content == "first\nsecond\n") break;
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    } while (std::chrono::steady_clock::now() < deadline);
    require(content == "first\nsecond\n", "background writes preserve ordering");
    std::remove(file.c_str());

    std::atomic<bool> release_write{false};
    std::atomic<bool> write_started{false};
    pm_tiny::log_io_queue queue(1024, 512);
    auto owner = std::make_shared<pm_tiny::log_io_queue::producer>();
    require(queue.submit(owner, 0, [&] {
        write_started.store(true);
        while (!release_write.load()) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }), "first bounded job accepted");
    while (!write_started.load()) std::this_thread::yield();
    require(!queue.submit(owner, 64, [] {}), "a slow producer cannot exceed its share of the queue");
    auto other = std::make_shared<pm_tiny::log_io_queue::producer>();
    require(queue.submit(other, 64, [] {}), "a slow producer leaves room for another producer");
    release_write.store(true);
    return 0;
}
