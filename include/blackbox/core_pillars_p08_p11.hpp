#pragma once

#if defined(SENTINEL_HAS_CENTURY_PILLARS)
#include <century/tier0_extreme_physics.hpp>
#include <century/tier1_kernel_propulsion.hpp>
#endif

#include <cmath>
#include <cstdint>

namespace blackbox::mitigation {

// Native blackbox-essential integration for owned Pillars P08 (TEMPEST/EMSEC) & P11 (eBPF live-patch)
class CoreHostPillars {
public:
    // P08: EMSEC & TEMPEST Physical Side-Channel Sentry (SDIP-27 Level A)
    [[nodiscard]] static bool is_tempest_emsec_safe(
        double rail_entropy_bits,
        double pmu_corr_coeff,
        double max_corr = 0.15) noexcept
    {
#if defined(SENTINEL_HAS_CENTURY_PILLARS)
        return sentinel::century::tier0::p08_tempest_emsec_safe(
            rail_entropy_bits, pmu_corr_coeff, max_corr);
#else
        return std::isfinite(rail_entropy_bits) && std::isfinite(pmu_corr_coeff) &&
               std::isfinite(max_corr) && max_corr >= 0.0 &&
               rail_entropy_bits >= 0.0 && std::abs(pmu_corr_coeff) <= max_corr;
#endif
    }

    // P11: Zero-Reboot eBPF Live-Patching Guard (freplace / RCU < 2 ms, 0 drops)
    [[nodiscard]] static bool is_ebpf_livepatch_safe(
        uint32_t old_gen,
        uint32_t new_gen,
        double swap_latency_ms,
        uint64_t dropped_packets,
        double max_swap_ms = 2.0) noexcept
    {
#if defined(SENTINEL_HAS_CENTURY_PILLARS)
        return sentinel::century::tier1::p11_ebpf_livepatch_safe(
            old_gen, new_gen, swap_latency_ms, dropped_packets, max_swap_ms);
#else
        return (new_gen > old_gen) && std::isfinite(swap_latency_ms) && std::isfinite(max_swap_ms) &&
               max_swap_ms >= 0.0 && swap_latency_ms >= 0.0 && swap_latency_ms <= max_swap_ms &&
               dropped_packets == 0ULL;
#endif
    }
};

} // namespace blackbox::mitigation