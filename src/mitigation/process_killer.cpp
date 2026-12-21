#include "process_killer.hpp"
#include <cerrno>
#include <csignal>
#include <cstring>
#include <iostream>
#include <unistd.h>

namespace blackbox::mitigation {

bool ProcessKiller::kill_process_by_pid(uint32_t pid) {
    if (pid <= 1) {
        std::cerr << "[Process Killer] Refused unsafe termination target PID: " << pid << std::endl;
        return false;
    }

    const pid_t target = static_cast<pid_t>(pid);
    if (target == getpid()) {
        std::cerr << "[Process Killer] Refused self-termination for PID: " << pid << std::endl;
        return false;
    }

    std::cout << "[Process Killer] Terminating malicious PID: " << pid << std::endl;
    if (kill(target, SIGKILL) != 0) {
        std::cerr << "[Process Killer] kill(" << pid << ") failed: " << std::strerror(errno) << std::endl;
        return false;
    }
    return true;
}

} // namespace blackbox::mitigation