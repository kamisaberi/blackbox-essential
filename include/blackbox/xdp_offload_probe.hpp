#pragma once

#include <cerrno>
#include <cstdint>
#include <cstring>
#include <linux/ethtool.h>
#include <linux/if_link.h>
#include <linux/sockios.h>
#include <net/if.h>
#include <string>
#include <string_view>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <unistd.h>
#include <vector>

#ifndef XDP_FLAGS_HW_MODE
#define XDP_FLAGS_HW_MODE (1U << 3)
#endif
#ifndef XDP_FLAGS_DRV_MODE
#define XDP_FLAGS_DRV_MODE (1U << 2)
#endif
#ifndef XDP_FLAGS_SKB_MODE
#define XDP_FLAGS_SKB_MODE (1U << 1)
#endif

namespace blackbox::mitigation {

struct XdpOffloadCapabilities {
    std::string  interface_name;
    bool         interface_exists{false};
    int          ifindex{0};
    bool         ethtool_queried{false};
    std::string  driver_name;
    std::string  fw_version;
    std::string  bus_info;
    bool         driver_supports_hw_xdp{false};
    bool         is_virtual_or_loopback{false};
    unsigned int recommended_flags{XDP_FLAGS_SKB_MODE};
    std::string  recommended_mode_name{"SKB_MODE"};
};

class XdpOffloadProbe {
public:
    static bool is_hw_xdp_capable_driver(std::string_view driver) noexcept {
        // Known SmartNIC / DPU drivers supporting BPF/XDP TCAM hardware offload (XDP_FLAGS_HW_MODE)
        return (driver == "nfp" ||
                driver == "mlx5_core" ||
                driver == "ice" ||
                driver == "ionic");
    }

    static bool is_virtual_driver_or_lo(std::string_view ifname, std::string_view driver) noexcept {
        if (ifname == "lo" || ifname.rfind("veth", 0) == 0 ||
            ifname.rfind("docker", 0) == 0 || ifname.rfind("br-", 0) == 0) {
            return true;
        }
        return (driver == "vmxnet3" ||
                driver == "virtio_net" ||
                driver == "veth" ||
                driver == "e1000" ||
                driver == "e1000e" ||
                driver == "hv_netvsc");
    }

    static const char* flags_to_mode_name(unsigned int flags) noexcept {
        if (flags & XDP_FLAGS_HW_MODE)  return "HW_MODE";
        if (flags & XDP_FLAGS_DRV_MODE) return "DRV_MODE";
        return "SKB_MODE";
    }

    static XdpOffloadCapabilities probe(const std::string& ifname) {
        XdpOffloadCapabilities cap{};
        cap.interface_name = ifname;

        if (ifname.empty() || ifname.size() >= IFNAMSIZ) {
            return cap;
        }

        const unsigned int idx = if_nametoindex(ifname.c_str());
        if (idx == 0) {
            return cap;
        }

        cap.interface_exists = true;
        cap.ifindex = static_cast<int>(idx);

        int sock = socket(AF_INET, SOCK_DGRAM, 0);
        if (sock >= 0) {
            struct ifreq ifr{};
            std::strncpy(ifr.ifr_name, ifname.c_str(), IFNAMSIZ - 1);

            struct ethtool_drvinfo drvinfo{};
            drvinfo.cmd = ETHTOOL_GDRVINFO;
            ifr.ifr_data = reinterpret_cast<char*>(&drvinfo);

            if (ioctl(sock, SIOCETHTOOL, &ifr) == 0) {
                cap.ethtool_queried = true;
                cap.driver_name = drvinfo.driver;
                cap.fw_version = drvinfo.fw_version;
                cap.bus_info = drvinfo.bus_info;
            }
            close(sock);
        }

        cap.is_virtual_or_loopback = is_virtual_driver_or_lo(ifname, cap.driver_name);
        cap.driver_supports_hw_xdp = !cap.is_virtual_or_loopback &&
                                     is_hw_xdp_capable_driver(cap.driver_name);

        if (cap.driver_supports_hw_xdp) {
            cap.recommended_flags = XDP_FLAGS_HW_MODE;
            cap.recommended_mode_name = "HW_MODE";
        } else if (!cap.is_virtual_or_loopback && cap.ethtool_queried) {
            cap.recommended_flags = XDP_FLAGS_DRV_MODE;
            cap.recommended_mode_name = "DRV_MODE";
        } else {
            cap.recommended_flags = XDP_FLAGS_SKB_MODE;
            cap.recommended_mode_name = "SKB_MODE";
        }

        return cap;
    }

    // Builds deterministic attach fallback order honoring BLACKBOX_XDP_MODE=hw|drv|skb|auto
    static std::vector<unsigned int> build_attach_ladder(
        std::string_view requested_mode,
        const XdpOffloadCapabilities& cap)
    {
        if (requested_mode == "hw") {
            return {XDP_FLAGS_HW_MODE};
        }
        if (requested_mode == "drv") {
            return {XDP_FLAGS_DRV_MODE};
        }
        if (requested_mode == "auto") {
            if (cap.driver_supports_hw_xdp) {
                return {XDP_FLAGS_HW_MODE, XDP_FLAGS_DRV_MODE, XDP_FLAGS_SKB_MODE};
            }
            if (!cap.is_virtual_or_loopback) {
                return {XDP_FLAGS_DRV_MODE, XDP_FLAGS_SKB_MODE};
            }
            return {XDP_FLAGS_SKB_MODE};
        }
        // Default: preserve legacy SKB_MODE behavior for VMware/Docker compatibility
        return {XDP_FLAGS_SKB_MODE};
    }
};

} // namespace blackbox::mitigation