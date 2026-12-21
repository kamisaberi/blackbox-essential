#include "ring_buffer.hpp"
#include <array>
#include <cstdint>
#include <mutex>

namespace blackbox::storage {

namespace {
    std::array<std::mutex, 64> g_producer_stripes;

    std::mutex& producer_mutex_for(const EventRingBuffer* self) {
        const size_t idx = (reinterpret_cast<uintptr_t>(self) >> 4) & (g_producer_stripes.size() - 1);
        return g_producer_stripes[idx];
    }
} // namespace

EventRingBuffer::EventRingBuffer(size_t capacity)
    : capacity_(capacity < 2 ? 2 : capacity) {
    buffer_.resize(capacity_);
}

bool EventRingBuffer::push(const SecurityEvent& event) {
    std::lock_guard<std::mutex> lock(producer_mutex_for(this));

    size_t current_tail = tail_.load(std::memory_order_relaxed);
    size_t next_tail = (current_tail + 1) % capacity_;

    if (next_tail == head_.load(std::memory_order_acquire)) {
        return false;
    }

    buffer_[current_tail] = event;
    tail_.store(next_tail, std::memory_order_release);
    return true;
}

std::optional<SecurityEvent> EventRingBuffer::pop() {
    size_t current_head = head_.load(std::memory_order_relaxed);

    if (current_head == tail_.load(std::memory_order_acquire)) {
        return std::nullopt;
    }

    SecurityEvent event = buffer_[current_head];
    head_.store((current_head + 1) % capacity_, std::memory_order_release);
    return event;
}

size_t EventRingBuffer::size() const {
    size_t h = head_.load(std::memory_order_acquire);
    size_t t = tail_.load(std::memory_order_acquire);
    return (t >= h) ? (t - h) : (capacity_ - h + t);
}

} // namespace blackbox::storage