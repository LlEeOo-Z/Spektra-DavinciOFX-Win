#pragma once

#include "engine_bridge.hpp"

#include <atomic>
#include <chrono>
#include <cstdlib>
#include <fstream>
#include <iomanip>
#include <mutex>
#include <string>
#include <thread>

namespace spektralab { namespace ofx { namespace diagnostics {

using Clock = std::chrono::steady_clock;

inline double milliseconds(Clock::time_point begin) {
    return std::chrono::duration<double, std::milli>(Clock::now() - begin).count();
}

inline std::atomic<int>& active_callbacks() {
    static std::atomic<int> value{0};
    return value;
}

inline std::atomic<int>& maximum_active_callbacks() {
    static std::atomic<int> value{0};
    return value;
}

inline std::atomic<unsigned long long>& callback_sequence() {
    static std::atomic<unsigned long long> value{0};
    return value;
}

inline const char* timing_log_path() {
    static const char* path = std::getenv("SPEKTRALAB_OFX_TIMING_LOG");
    return path && *path ? path : nullptr;
}

inline bool memory_logging_enabled() {
    static const bool enabled = [] {
        const char* value = std::getenv("SPEKTRALAB_OFX_MEMORY_LOG");
        return timing_log_path() && value && std::string(value) == "1";
    }();
    return enabled;
}

inline std::mutex& timing_log_mutex() {
    static std::mutex value;
    return value;
}

// Opt-in whole-callback instrumentation. The effect still serialises its
// renderer while this probe establishes whether Resolve overlaps callbacks.
class CallbackTiming {
public:
    explicit CallbackTiming(double time) : begin_(Clock::now()), time_(time),
        sequence_(++callback_sequence()), active_at_entry_(++active_callbacks()) {
        int maximum = maximum_active_callbacks().load();
        while (active_at_entry_ > maximum &&
               !maximum_active_callbacks().compare_exchange_weak(maximum, active_at_entry_)) {}
    }

    ~CallbackTiming() { --active_callbacks(); }

    void effect_lock_acquired() { effect_lock_wait_ms_ = milliseconds(begin_); }

    void finish(uint32_t width, uint32_t height, RenderQuality quality,
                double input_copy_ms, double output_ms, const RenderStats& stats,
                uintptr_t instance, double fetch_ms, bool interactive, bool draft,
                bool sequential, double scale_x, double scale_y) {
        const char* path = timing_log_path();
        if (!path) return;
        // End before logging: concurrent writers must not inflate render time.
        const auto end = Clock::now();
        const double callback_ms = std::chrono::duration<double, std::milli>(end - begin_).count();
        const char* header = "sequence,time,thread,width,height,quality,input_copy_ms,hash_ms,open_ms,"
            "engine_ms,result_copy_ms,bridge_total_ms,output_ms,callback_total_ms,"
            "opened_new_session,result_cache_hit,active_at_entry,max_active,"
            "schema_version,run_id,instance,start_ms,end_ms,effect_lock_wait_ms,engine_lock_wait_ms,"
            "fetch_ms,interactive,draft,sequential,scale_x,scale_y,engine_width,engine_height";
        std::lock_guard<std::mutex> lock(timing_log_mutex());
        // Never append new-width rows below an older header. Keep old logs and
        // route this schema to a sidecar when the requested path already exists.
        std::string output_path(path);
        std::ifstream existing(path);
        std::string previous_header;
        if (std::getline(existing, previous_header)) {
            if (!previous_header.empty() && previous_header.back() == '\r') previous_header.pop_back();
            if (previous_header != header) output_path += ".v2.csv";
        }
        std::ofstream out(output_path, std::ios::app);
        if (!out) return;
        out.seekp(0, std::ios::end);
        if (out.tellp() == 0) {
            out << header << '\n';
        }
        out << sequence_ << ',' << std::setprecision(17) << time_ << ','
            << std::this_thread::get_id() << ',' << width << ',' << height << ','
            << (quality == RenderQuality::Preview ? "live" : "full") << ','
            << std::fixed << std::setprecision(3)
            << input_copy_ms << ',' << stats.hash_ms << ',' << stats.open_ms << ','
            << stats.engine_wall_ms << ',' << stats.result_copy_ms << ',' << stats.total_ms << ','
            << output_ms << ',' << callback_ms << ','
            << stats.opened_new_session << ',' << stats.result_cache_hit << ','
            << active_at_entry_ << ',' << maximum_active_callbacks().load() << ','
            << 2 << ',' << run_id() << ',' << instance << ',' << std::setprecision(6)
            << std::chrono::duration<double, std::milli>(begin_.time_since_epoch()).count() << ','
            << std::chrono::duration<double, std::milli>(end.time_since_epoch()).count() << ','
            << effect_lock_wait_ms_ << ',' << stats.engine_lock_wait_ms << ',' << fetch_ms << ','
            << interactive << ',' << draft << ',' << sequential << ',' << scale_x << ',' << scale_y << ','
            << stats.engine_width << ',' << stats.engine_height << '\n';
        if (!stats.memory_json.empty()) {
            std::ofstream memory(output_path + ".memory.jsonl", std::ios::app);
            memory << "{\"run_id\":\"" << run_id() << "\",\"sequence\":" << sequence_
                   << ",\"report\":" << stats.memory_json << "}\n";
        }
    }

private:
    static long long run_id() {
        static const auto value = Clock::now().time_since_epoch().count();
        return static_cast<long long>(value);
    }
    Clock::time_point begin_;
    double time_;
    unsigned long long sequence_;
    int active_at_entry_;
    double effect_lock_wait_ms_ = 0.0;
};

}}}  // namespace spektralab::ofx::diagnostics
