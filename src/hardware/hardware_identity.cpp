#include "blackbox/hardware_identity.hpp"
#include <cerrno>
#include <fcntl.h>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <openssl/sha.h>
#include <sstream>
#include <unistd.h>

namespace blackbox {

std::string HardwareIdentity::read_sysfs_file(const std::string& path) {
    std::ifstream file(path);
    if (!file.is_open()) {
        return "";
    }
    std::string content;
    std::getline(file, content);

    const size_t first = content.find_first_not_of(" \t\r\n");
    if (first == std::string::npos) {
        return "";
    }
    const size_t last = content.find_last_not_of(" \t\r\n");
    return content.substr(first, last - first + 1);
}

std::string HardwareIdentity::compute_sha256(const std::string& input) {
    unsigned char hash[SHA256_DIGEST_LENGTH];
    SHA256(reinterpret_cast<const unsigned char*>(input.data()), input.size(), hash);

    std::ostringstream ss;
    for (int i = 0; i < SHA256_DIGEST_LENGTH; ++i) {
        ss << std::hex << std::setw(2) << std::setfill('0') << static_cast<int>(hash[i]);
    }
    return ss.str();
}

std::string HardwareIdentity::status_to_string(TPMStatus status) {
    switch (status) {
        case TPMStatus::PhysicalHardwareTPM: return "Physical Hardware TPM 2.0";
        case TPMStatus::VirtualTPM:          return "Virtual TPM 2.0 (vTPM / Hypervisor)";
        case TPMStatus::SoftwareFallback:     return "Software Fallback (DMI UUID + Machine-ID)";
        default:                             return "Unknown";
    }
}

HardwareNodeInfo HardwareIdentity::get_node_info() {
    HardwareNodeInfo info;

    bool has_tpm = false;
    const char* tpm_paths[] = {"/dev/tpmrm0", "/dev/tpm0"};
    for (const char* dev : tpm_paths) {
        int fd = open(dev, O_RDWR);
        if (fd >= 0) {
            close(fd);
            has_tpm = true;
            break;
        }
        if (errno == EACCES || errno == EPERM) {
            int rfd = open(dev, O_RDONLY);
            if (rfd >= 0) {
                close(rfd);
            }
            if (access(dev, F_OK) == 0) {
                has_tpm = true;
                break;
            }
        }
    }

    if (has_tpm) {
        std::string desc = read_sysfs_file("/sys/class/tpm/tpm0/device/description");
        if (desc.empty()) {
            desc = read_sysfs_file("/sys/class/tpm/tpm0/device/id");
        }
        info.tpm_description = desc.empty() ? "TPM 2.0 Device" : desc;

        if (desc.find("VMW") != std::string::npos ||
            desc.find("VMware") != std::string::npos ||
            desc.find("QEMU") != std::string::npos ||
            desc.find("MSFT") != std::string::npos ||
            desc.find("swtpm") != std::string::npos) {
            info.tpm_status = TPMStatus::VirtualTPM;
        } else {
            info.tpm_status = TPMStatus::PhysicalHardwareTPM;
        }
    } else {
        info.tpm_status = TPMStatus::SoftwareFallback;
        info.tpm_description = "None (Simulated Node Identity)";
    }

    std::string dmi_uuid = read_sysfs_file("/sys/class/dmi/id/product_uuid");
    if (dmi_uuid.empty()) {
        dmi_uuid = read_sysfs_file("/etc/machine-id");
    }
    if (dmi_uuid.empty()) {
        dmi_uuid = "BLACKBOX-GENERIC-NODE-001";
    }
    info.hardware_uuid = dmi_uuid;

    std::string raw_identity = info.hardware_uuid + ":" + info.tpm_description;
    info.unique_node_fingerprint = compute_sha256(raw_identity).substr(0, 32);

    return info;
}

} // namespace blackbox