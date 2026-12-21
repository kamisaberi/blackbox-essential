#include "ai_manager.hpp"
#include <cmath>
#include <iostream>

namespace blackbox::ai {

AIManager::AIManager(const ModelConfig& config) {
    initialize(config);
}

AIManager::AIManager(xinfer::Target target,
                     const std::string& model_path,
                     const std::string& input_tensor_name,
                     const std::string& output_tensor_name) {
    ModelConfig cfg;
    cfg.target = target;
    cfg.model_path = model_path;
    cfg.input_tensor_name = input_tensor_name;
    cfg.output_tensor_name = output_tensor_name;
    initialize(cfg);
}

bool AIManager::initialize(const ModelConfig& config) {
    config_ = config;
    try {
        xinfer_engine_ = std::make_unique<xinfer::Engine>(config_.target);

        if (!config_.model_path.empty()) {
            std::cout << "[Blackbox AI] Loading Model via libxinfer.so: " << config_.model_path << std::endl;
            xinfer_engine_->load_model(config_.model_path);
            std::cout << "[Blackbox AI] Model successfully compiled in accelerator RAM!" << std::endl;
        }

        is_initialized_ = true;
        std::cout << "[Blackbox AI] Mapped Input Tensor: [" << config_.input_tensor_name
                  << "] | Output Tensor: [" << config_.output_tensor_name << "]" << std::endl;
        return true;

    } catch (const std::exception& e) {
        std::cerr << "[Blackbox AI Warning] Model load deferred: " << e.what() << std::endl;
        is_initialized_ = false;
        return false;
    }
}

float AIManager::analyze_event(SecurityEvent& event) {
    if (!is_initialized_ || !xinfer_engine_ || event.features.empty()) {
        return event.anomaly_score;
    }

    try {
        xinfer::Tensor& input = xinfer_engine_->get_input_tensor(config_.input_tensor_name);
        const size_t src_bytes = event.features.size() * sizeof(float);
        const size_t dst_bytes = input.get_size_in_bytes();
        if (dst_bytes > 0 && src_bytes > dst_bytes) {
            std::cerr << "[Blackbox AI Warning] Feature vector (" << src_bytes
                      << " B) exceeds input tensor capacity (" << dst_bytes << " B)." << std::endl;
            return event.anomaly_score;
        }

        input.copy_from_host(event.features.data(), src_bytes);
        xinfer_engine_->infer();

        xinfer::Tensor& output = xinfer_engine_->get_output_tensor(config_.output_tensor_name);
        const float* out_ptr = output.data<float>();
        if (!out_ptr || output.element_count() == 0) {
            return event.anomaly_score;
        }

        const float score = out_ptr[0];
        return std::isfinite(score) ? score : event.anomaly_score;

    } catch (const std::exception& e) {
        std::cerr << "[Blackbox AI Warning] Inference fallback: " << e.what() << std::endl;
        return event.anomaly_score;
    } catch (...) {
        std::cerr << "[Blackbox AI Warning] Unknown inference exception; using fallback score." << std::endl;
        return event.anomaly_score;
    }
}

} // namespace blackbox::ai