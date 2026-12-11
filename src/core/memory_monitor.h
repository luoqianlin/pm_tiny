#ifndef PM_TINY_MEMORY_MONITOR_H
#define PM_TINY_MEMORY_MONITOR_H

#include <cstdint>

namespace pm_tiny {

struct memory_monitor_config {
    std::int64_t threshold_kib = 0;   // soft RSS threshold in KiB; 0 disables breach detection
    int required_samples = 3;         // consecutive over-threshold samples required to breach
    std::int64_t interval_ms = 10000; // sampling interval in milliseconds
};

struct memory_monitor_state {
    std::uint64_t generation = 0;
    std::int64_t next_sample_due_ms = 0;
    int consecutive_breach = 0;
    int breach_count = 0;
    std::int64_t peak_rss_kib = -1;
};

// True when breach detection is configured (soft threshold enabled).
bool memory_monitor_enabled(const memory_monitor_config &config);

// Record one RSS sample for the given process generation. Returns true when the
// sample completes a consecutive over-threshold sequence and the caller should
// act. The consecutive counter resets after a reported breach, while breach_count
// records the number of reported breaches for the current generation. The next breach
// requires a fresh sequence of consecutive samples. Samples with rss_kib < 0
// are unreadable and leave the breach counter unchanged. A generation change
// resets the state so stale samples never affect a new process instance.
bool memory_monitor_sample(const memory_monitor_config &config,
                           memory_monitor_state &state,
                           std::uint64_t generation,
                           std::int64_t now_ms,
                           std::int64_t rss_kib);

// Reset monitoring state for a fresh process generation.
void memory_monitor_reset(memory_monitor_state &state,
                          std::uint64_t generation,
                          std::int64_t now_ms,
                          std::int64_t interval_ms);

} // namespace pm_tiny

#endif //PM_TINY_MEMORY_MONITOR_H
