#include "memory_monitor.h"

#include <cstdlib>
#include <iostream>

namespace {
void expect(bool condition, const char *message) {
    if (!condition) {
        std::cerr << message << std::endl;
        std::abort();
    }
}
}

int main() {
    pm_tiny::memory_monitor_config config;
    config.threshold_kib = 1000;
    config.required_samples = 3;
    config.interval_ms = 10000;

    pm_tiny::memory_monitor_state state;
    expect(pm_tiny::memory_monitor_enabled(config), "threshold should enable monitoring");
    expect(!pm_tiny::memory_monitor_enabled(pm_tiny::memory_monitor_config{}),
           "zero threshold should disable monitoring");

    // Below-threshold samples never breach.
    expect(!pm_tiny::memory_monitor_sample(config, state, 1, 0, 900), "below threshold must not breach");
    expect(state.peak_rss_kib == 900, "peak should track first sample");
    expect(state.next_sample_due_ms == 10000, "next sample should respect the interval");

    // Exactly the threshold is not a breach (strictly greater required).
    expect(!pm_tiny::memory_monitor_sample(config, state, 1, 10000, 1000), "threshold equality must not breach");

    // Two consecutive breaches are not enough; the third triggers and resets.
    expect(!pm_tiny::memory_monitor_sample(config, state, 1, 20000, 1500), "first over sample must not breach");
    expect(state.consecutive_breach == 1, "consecutive counter should advance");
    expect(!pm_tiny::memory_monitor_sample(config, state, 1, 30000, 1600), "second over sample must not breach");
    expect(pm_tiny::memory_monitor_sample(config, state, 1, 40000, 1700), "third consecutive sample should breach");
    expect(state.consecutive_breach == 0, "breach should reset the consecutive counter");
    expect(state.breach_count == 1, "reported breach count should increment");
    expect(state.peak_rss_kib == 1700, "peak should track the highest sample");

    // A drop below the threshold resets the consecutive counter.
    expect(!pm_tiny::memory_monitor_sample(config, state, 1, 50000, 1800), "over sample one");
    expect(!pm_tiny::memory_monitor_sample(config, state, 1, 60000, 1900), "over sample two");
    expect(!pm_tiny::memory_monitor_sample(config, state, 1, 70000, 500), "drop should not breach");
    expect(state.consecutive_breach == 0, "drop below threshold should reset the counter");

    // Unreadable samples leave the counter unchanged.
    expect(!pm_tiny::memory_monitor_sample(config, state, 1, 80000, 1500), "over sample before unreadable");
    expect(!pm_tiny::memory_monitor_sample(config, state, 1, 90000, -1), "unreadable sample must not breach");
    expect(state.consecutive_breach == 1, "unreadable sample should keep the counter");

    // A generation change resets monitoring state.
    pm_tiny::memory_monitor_sample(config, state, 1, 100000, 1500);
    expect(state.consecutive_breach == 2, "counter should keep accumulating");
    expect(!pm_tiny::memory_monitor_sample(config, state, 2, 110000, 1500),
           "new generation must not breach on the first sample");
    expect(state.consecutive_breach == 1, "new generation should restart counting from this sample");
    expect(state.peak_rss_kib == 1500, "new generation should reset the peak");
    expect(state.generation == 2, "state should track the new generation");
    expect(state.breach_count == 0, "new generation should reset reported breach count");

    // Disabled threshold keeps peak tracking without ever breaching.
    pm_tiny::memory_monitor_config peak_only;
    peak_only.interval_ms = 5000;
    pm_tiny::memory_monitor_state peak_state;
    expect(!pm_tiny::memory_monitor_sample(peak_only, peak_state, 1, 0, 12345), "no threshold must never breach");
    expect(peak_state.peak_rss_kib == 12345, "peak tracking should work without threshold");

    pm_tiny::memory_monitor_reset(peak_state, 7, 1000, 5000);
    expect(peak_state.generation == 7 && peak_state.peak_rss_kib == -1 &&
           peak_state.consecutive_breach == 0 && peak_state.breach_count == 0 &&
           peak_state.next_sample_due_ms == 6000,
           "explicit reset should clear state for the new generation");
    std::cout << "memory_monitor_test passed" << std::endl;
    return EXIT_SUCCESS;
}
