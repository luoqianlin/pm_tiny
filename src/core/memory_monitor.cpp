#include "memory_monitor.h"

#include <algorithm>

namespace pm_tiny {

bool memory_monitor_enabled(const memory_monitor_config &config) {
    return config.threshold_kib > 0;
}

bool memory_monitor_sample(const memory_monitor_config &config,
                           memory_monitor_state &state,
                           std::uint64_t generation,
                           std::int64_t now_ms,
                           std::int64_t rss_kib) {
    if (state.generation != generation) {
        memory_monitor_reset(state, generation, now_ms, config.interval_ms);
    } else {
        state.next_sample_due_ms = now_ms + std::max<std::int64_t>(1, config.interval_ms);
    }
    if (rss_kib < 0) return false;
    if (rss_kib > state.peak_rss_kib) state.peak_rss_kib = rss_kib;
    if (config.threshold_kib <= 0) return false;
    if (rss_kib > config.threshold_kib) {
        ++state.consecutive_breach;
        if (state.consecutive_breach >= std::max(1, config.required_samples)) {
            state.consecutive_breach = 0;
            ++state.breach_count;
            return true;
        }
        return false;
    }
    state.consecutive_breach = 0;
    return false;
}

void memory_monitor_reset(memory_monitor_state &state,
                          std::uint64_t generation,
                          std::int64_t now_ms,
                          std::int64_t interval_ms) {
    state = memory_monitor_state{};
    state.generation = generation;
    state.next_sample_due_ms = now_ms + std::max<std::int64_t>(1, interval_ms);
}

} // namespace pm_tiny
