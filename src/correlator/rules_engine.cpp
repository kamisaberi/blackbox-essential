#include "rules_engine.hpp"
#include <cmath>
#include <iostream>

namespace blackbox::correlator {

RulesEngine::RulesEngine(mitigation::EBPFBlocker& blocker) : blocker_(blocker) {}

void RulesEngine::process_event(SecurityEvent& event) {
    if (!std::isfinite(event.anomaly_score)) {
        event.anomaly_score = 0.0f;
    }

    if (event.anomaly_score >= 0.85f) {
        event.level = ThreatLevel::Critical;
        event.action_taken = ActionType::EBPFBlockIP;
    } else if (event.anomaly_score >= 0.65f) {
        event.level = ThreatLevel::High;
        event.action_taken = ActionType::LogOnly;
    } else {
        event.level = ThreatLevel::Info;
        event.action_taken = ActionType::None;
    }

    bool block_succeeded = false;
    if (event.action_taken == ActionType::EBPFBlockIP && !event.source_ip.empty()) {
        block_succeeded = blocker_.block_ip(event.source_ip);
        if (!block_succeeded) {
            event.action_taken = ActionType::LogOnly;
        }
    }

    if (event.level >= ThreatLevel::High) {
        std::cout << "[Blackbox Alert] Threat Level: " << threat_level_to_string(event.level)
                  << " | IP: " << event.source_ip
                  << " | Score: " << event.anomaly_score
                  << " | Action: " << (block_succeeded ? "eBPF IP Blocked" : "Logged")
                  << std::endl;
    }
}

} // namespace blackbox::correlator