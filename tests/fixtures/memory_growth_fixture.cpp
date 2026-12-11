#include <chrono>
#include <cstddef>
#include <cstdlib>
#include <thread>
#include <vector>

int main(int argc, char **argv) {
    const std::size_t kib = argc > 1 ? static_cast<std::size_t>(std::strtoul(argv[1], nullptr, 10)) : 16384;
    const int hold_ms = argc > 2 ? std::atoi(argv[2]) : 60000;
    std::vector<unsigned char> allocation(kib * 1024u, 0);
    for (std::size_t offset = 0; offset < allocation.size(); offset += 4096u) allocation[offset] = 1;
    std::this_thread::sleep_for(std::chrono::milliseconds(hold_ms));
    return allocation.empty() ? 1 : 0;
}
