#include "core/persistence_worker.h"

#include <atomic>
#include <cassert>
#include <chrono>
#include <thread>

int main() {
    pm_tiny::persistence_worker worker;
    std::atomic<bool> release{false};
    assert(worker.submit([&release]() {
        while (!release.load()) std::this_thread::yield();
        return pm_tiny::persistence_result{17, "first"};
    }));
    assert(worker.busy());
    assert(!worker.submit([]() { return pm_tiny::persistence_result{0, {}}; }));
    pm_tiny::persistence_result result;
    assert(!worker.poll(result));
    release.store(true);
    for (int attempt = 0; attempt < 100 && !worker.poll(result); ++attempt) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    assert(result.code == 17 && result.message == "first");
    assert(!worker.busy());
    assert(worker.submit([]() { return pm_tiny::persistence_result{23, "second"}; }));
    worker.wait();
    assert(worker.poll(result));
    assert(result.code == 23 && result.message == "second");
    assert(worker.submit([]() -> pm_tiny::persistence_result { throw 1; }));
    worker.wait();
    assert(worker.poll(result));
    assert(result.code == -1 && !result.message.empty());
    return 0;
}
