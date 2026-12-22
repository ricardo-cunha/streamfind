#pragma once

#include <chrono>
#include <cstdint>
#include <map>
#include <string>
#include <nlohmann/json.hpp>

namespace streamfind::timing {

struct Stat {
    std::uint64_t count{0};
    std::uint64_t nanoseconds{0};
};

struct Collector {
    std::map<std::string, Stat> stages;

    nlohmann::json to_json() const {
        auto result = nlohmann::json::object();
        for (const auto &[name, stat] : stages)
            result[name] = {{"count", stat.count}, {"duration_ns", stat.nanoseconds}};
        return result;
    }
};

inline thread_local Collector *active_collector = nullptr;

class Activation {
public:
    explicit Activation(Collector *collector) noexcept : previous_(active_collector) {
        active_collector = collector;
    }
    ~Activation() { active_collector = previous_; }
    Activation(const Activation &) = delete;
    Activation &operator=(const Activation &) = delete;
private:
    Collector *previous_;
};

class Scope {
public:
    explicit Scope(const char *name) : collector_(active_collector), name_(name) {
        if (collector_) start_ = std::chrono::steady_clock::now();
    }
    ~Scope() noexcept {
        if (!collector_) return;
        const auto elapsed = std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::steady_clock::now() - start_).count();
        try {
            auto &stat = collector_->stages[name_];
            ++stat.count;
            stat.nanoseconds += static_cast<std::uint64_t>(elapsed);
        } catch (...) {}
    }
    Scope(const Scope &) = delete;
    Scope &operator=(const Scope &) = delete;
private:
    Collector *collector_;
    const char *name_;
    std::chrono::steady_clock::time_point start_{};
};

}  // namespace streamfind::timing
