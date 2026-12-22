#include "blackbox/xdp_offload_probe.hpp"
#include <iostream>
#include <string>

#define REQUIRE(cond)                                                              \
    do {                                                                           \
        if (!(cond)) {                                                             \
            std::cerr << "[FAIL] Line " << __LINE__ << ": " #cond << std::endl;   \
            return 1;                                                              \
        }                                                                          \
    } while (0)

int main() {
    using blackbox::mitigation::XdpOffloadCapabilities;
    using blackbox::mitigation::XdpOffloadProbe;

    std::cout << "========================================================\n"
              << "  BLACKBOX-ESSENTIAL PILLAR P01 XDP OFFLOAD PROBE TEST\n"
              << "========================================================\n";

    // 1. Live probe on loopback ('lo')
    const auto lo = XdpOffloadProbe::probe("lo");
    REQUIRE(lo.interface_exists == true);
    REQUIRE(lo.ifindex > 0);
    REQUIRE(lo.is_virtual_or_loopback == true);
    REQUIRE(lo.driver_supports_hw_xdp == false);
    REQUIRE(lo.recommended_flags == XDP_FLAGS_SKB_MODE);
    REQUIRE(lo.recommended_mode_name == "SKB_MODE");

    // 2. Non-existent interface rejected cleanly
    const auto missing = XdpOffloadProbe::probe("__no_such_nic0__");
    REQUIRE(missing.interface_exists == false);
    REQUIRE(missing.ifindex == 0);

    // 3. SmartNIC (e.g., nfp / mlx5_core) auto-negotiation ladder: HW -> DRV -> SKB
    XdpOffloadCapabilities smartnic{};
    smartnic.driver_name = "mlx5_core";
    smartnic.driver_supports_hw_xdp = true;
    smartnic.is_virtual_or_loopback = false;

    const auto auto_hw = XdpOffloadProbe::build_attach_ladder("auto", smartnic);
    REQUIRE(auto_hw.size() == 3);
    REQUIRE(auto_hw[0] == XDP_FLAGS_HW_MODE);
    REQUIRE(auto_hw[1] == XDP_FLAGS_DRV_MODE);
    REQUIRE(auto_hw[2] == XDP_FLAGS_SKB_MODE);

    // 4. Virtual NIC (vmxnet3) auto-negotiation stays strictly SKB_MODE
    XdpOffloadCapabilities vm_nic{};
    vm_nic.driver_name = "vmxnet3";
    vm_nic.driver_supports_hw_xdp = false;
    vm_nic.is_virtual_or_loopback = true;

    const auto auto_vm = XdpOffloadProbe::build_attach_ladder("auto", vm_nic);
    REQUIRE(auto_vm.size() == 1);
    REQUIRE(auto_vm[0] == XDP_FLAGS_SKB_MODE);

    // 5. Explicit modes honored verbatim
    REQUIRE(XdpOffloadProbe::build_attach_ladder("hw", smartnic) == std::vector<unsigned int>{XDP_FLAGS_HW_MODE});
    REQUIRE(XdpOffloadProbe::build_attach_ladder("drv", smartnic) == std::vector<unsigned int>{XDP_FLAGS_DRV_MODE});
    REQUIRE(XdpOffloadProbe::build_attach_ladder("skb", smartnic) == std::vector<unsigned int>{XDP_FLAGS_SKB_MODE});

    std::cout << "[PASS] Pillar P01: SIOCETHTOOL probe, SmartNIC HW->DRV->SKB ladder & virtual NIC fallback verified.\n";
    return 0;
}