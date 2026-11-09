#include "blackbox/core_pillars_p08_p11.hpp"
#include "blackbox/xdp_offload_probe.hpp"

#include <iostream>
#include <limits>

#define REQUIRE(cond)                                                            \
    do {                                                                         \
        if (!(cond)) {                                                           \
            std::cerr << "[FAIL] Line " << __LINE__ << ": " #cond << std::endl;  \
            return 1;                                                            \
        }                                                                        \
    } while (0)

int main() {
    using blackbox::mitigation::CoreHostPillars;
    using blackbox::mitigation::XdpOffloadProbe;
    const double qnan = std::numeric_limits<double>::quiet_NaN();

    std::cout << "=================================================================\n"
              << "  BLACKBOX-ESSENTIAL OWNED PILLARS P01 / P08 / P11 TEST SUITE\n"
              << "=================================================================\n";

    // P08: TEMPEST / EMSEC SDIP-27 Level A
    REQUIRE(CoreHostPillars::is_tempest_emsec_safe(4.0, 0.05));
    REQUIRE(!CoreHostPillars::is_tempest_emsec_safe(4.0, 0.35));
    REQUIRE(!CoreHostPillars::is_tempest_emsec_safe(-1.0, 0.05));
    REQUIRE(!CoreHostPillars::is_tempest_emsec_safe(qnan, 0.05));
    REQUIRE(!CoreHostPillars::is_tempest_emsec_safe(4.0, 0.05, qnan));

    // P11: Zero-reboot eBPF live-patch safety
    REQUIRE(CoreHostPillars::is_ebpf_livepatch_safe(1U, 2U, 0.45, 0ULL));
    REQUIRE(!CoreHostPillars::is_ebpf_livepatch_safe(2U, 2U, 0.45, 0ULL));
    REQUIRE(!CoreHostPillars::is_ebpf_livepatch_safe(1U, 2U, 2.50, 0ULL));
    REQUIRE(!CoreHostPillars::is_ebpf_livepatch_safe(1U, 2U, 0.45, 1ULL));
    REQUIRE(!CoreHostPillars::is_ebpf_livepatch_safe(1U, 2U, qnan, 0ULL));

    // P01: Cross-check loopback stays SKB_MODE while SmartNIC driver resolves HW_MODE
    const auto lo_cap = XdpOffloadProbe::probe("lo");
    REQUIRE(lo_cap.interface_exists && lo_cap.recommended_mode_name == "SKB_MODE");
    REQUIRE(XdpOffloadProbe::is_hw_xdp_capable_driver("mlx5_core"));

    std::cout << "[PASS] blackbox-essential native P01, P08 & P11 checks verified.\n";
    return 0;
}