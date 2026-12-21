#include "blackbox/engine_instance.hpp"
#include "blackbox/event.hpp"
#include "ai/ai_manager.hpp"
#include "correlator/rules_engine.hpp"
#include "mitigation/ebpf_blocker.hpp"
#include "storage/ring_buffer.hpp"
#include "storage/database.hpp"

#include <atomic>
#include <chrono>
#include <deque>
#include <fstream>
#include <iostream>
#include <mutex>
#include <sstream>
#include <thread>

namespace blackbox {

namespace {
    struct EngineRuntimeDefaults {
        std::string db_path{"blackbox_audit.db"};
        std::string model_path{"version-RFB-320.onnx"};
        std::string input_tensor{"input"};
        std::string output_tensor{"scores"};
    };

    bool extract_json_str(const std::string& doc, const std::string& key, std::string& out) {
        const std::string needle = "\"" + key + "\"";
        size_t pos = doc.find(needle);
        if (pos == std::string::npos) return false;
        pos = doc.find(':', pos + needle.size());
        if (pos == std::string::npos) return false;
        const size_t q1 = doc.find('"', pos + 1);
        if (q1 == std::string::npos) return false;
        const size_t q2 = doc.find('"', q1 + 1);
        if (q2 == std::string::npos) return false;
        out = doc.substr(q1 + 1, q2 - q1 - 1);
        return true;
    }

    EngineRuntimeDefaults load_runtime_defaults(const std::string& config_path) {
        EngineRuntimeDefaults cfg;
        if (config_path.empty()) return cfg;

        std::ifstream file(config_path);
        if (!file.is_open()) return cfg;

        std::ostringstream ss;
        ss << file.rdbuf();
        const std::string doc = ss.str();

        std::string val;
        if (extract_json_str(doc, "db_path", val) && !val.empty()) cfg.db_path = val;
        if (extract_json_str(doc, "model_path", val) && !val.empty()) cfg.model_path = val;
        if (extract_json_str(doc, "input_tensor_name", val) && !val.empty()) cfg.input_tensor = val;
        if (extract_json_str(doc, "output_tensor_name", val) && !val.empty()) cfg.output_tensor = val;
        return cfg;
    }
} // namespace

class BlackboxEngine::Impl {
public:
    explicit Impl(const std::string& config_path)
        : cfg_(load_runtime_defaults(config_path)),
          db_(cfg_.db_path),
          ebpf_blocker_(),
          rules_engine_(ebpf_blocker_),
          ai_manager_(xinfer::Target::OpenVINO, cfg_.model_path, cfg_.input_tensor, cfg_.output_tensor) {
        std::cout << "[libblackbox.so] Initialized Blackbox Engine Instance (" << config_path << ")" << std::endl;
    }

    ~Impl() {
        stop();
    }

    bool start() {
        if (running_.exchange(true)) return true;

        worker_thread_ = std::thread([this]() {
            while (running_) {
                auto event_opt = ring_buffer_.pop();
                if (event_opt.has_value()) {
                    auto event = event_opt.value();

                    event.anomaly_score = ai_manager_.analyze_event(event);
                    rules_engine_.process_event(event);
                    db_.log_event(event);

                    {
                        std::lock_guard<std::mutex> lock(threat_mutex_);
                        recent_threats_.push_front(event);
                        if (recent_threats_.size() > 100) {
                            recent_threats_.pop_back();
                        }
                    }
                } else {
                    std::this_thread::sleep_for(std::chrono::microseconds(100));
                }
            }
        });

        std::cout << "[libblackbox.so] Engine processing loop started." << std::endl;
        return true;
    }

    void stop() {
        if (!running_.exchange(false)) return;
        if (worker_thread_.joinable()) {
            worker_thread_.join();
        }
        const uint64_t drops = dropped_events_.load(std::memory_order_relaxed);
        if (drops > 0) {
            std::cerr << "[libblackbox.so] Total ring-buffer dropped events during session: " << drops << std::endl;
        }
        std::cout << "[libblackbox.so] Engine processing loop stopped." << std::endl;
    }

    void submit_event(const SecurityEvent& event) {
        if (!ring_buffer_.push(event)) {
            const uint64_t count = dropped_events_.fetch_add(1, std::memory_order_relaxed) + 1;
            if (count == 1 || (count % 1000) == 0) {
                std::cerr << "[libblackbox.so Warning] Event ring buffer saturated; dropped count=" << count << std::endl;
            }
        }
    }

    bool block_ip(const std::string& ip) {
        return ebpf_blocker_.block_ip(ip);
    }

    bool unblock_ip(const std::string& ip) {
        return ebpf_blocker_.unblock_ip(ip);
    }

    bool is_running() const { return running_.load(); }

    std::vector<SecurityEvent> get_recent_threats(size_t limit) {
        std::lock_guard<std::mutex> lock(threat_mutex_);
        std::vector<SecurityEvent> result;
        for (size_t i = 0; i < limit && i < recent_threats_.size(); ++i) {
            result.push_back(recent_threats_[i]);
        }
        return result;
    }

private:
    EngineRuntimeDefaults cfg_;
    std::atomic<bool> running_{false};
    std::atomic<uint64_t> dropped_events_{0};
    std::thread worker_thread_;

    storage::EventRingBuffer ring_buffer_{2048};
    storage::Database db_;
    mitigation::EBPFBlocker ebpf_blocker_;
    correlator::RulesEngine rules_engine_;
    ai::AIManager ai_manager_;

    std::mutex threat_mutex_;
    std::deque<SecurityEvent> recent_threats_;
};

BlackboxEngine::BlackboxEngine(const std::string& config_file_path)
    : impl_(std::make_unique<Impl>(config_file_path)) {}

BlackboxEngine::~BlackboxEngine() = default;

bool BlackboxEngine::start() { return impl_->start(); }
void BlackboxEngine::stop() { impl_->stop(); }
void BlackboxEngine::submit_event(const SecurityEvent& event) { impl_->submit_event(event); }
bool BlackboxEngine::block_ip_address(const std::string& ip) { return impl_->block_ip(ip); }
bool BlackboxEngine::unblock_ip_address(const std::string& ip) { return impl_->unblock_ip(ip); }
bool BlackboxEngine::is_running() const { return impl_->is_running(); }
std::vector<SecurityEvent> BlackboxEngine::get_recent_threats(size_t limit) {
    return impl_->get_recent_threats(limit);
}

} // namespace blackbox