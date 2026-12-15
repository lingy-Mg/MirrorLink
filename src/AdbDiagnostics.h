#pragma once
#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <ostream>

namespace core {
// Opt-in process totals. Never store command lines, paths or device identifiers.
enum class AdbPhase {
    Host,
    Shell,
    Directory,
    File,
    Cli,
    AppList,
    Icons,
    ManagerOpen,
    ManagerXaml,
    Count
};
struct AdbTiming {
    using Clock = std::chrono::steady_clock;
    struct Sample {
        std::atomic<uint64_t> count, total, maximum;
    };
    inline static std::atomic_bool enabled{false};
    inline static std::array<Sample, static_cast<size_t>(AdbPhase::Count)> phases{};
    explicit AdbTiming(AdbPhase phase) {
        if (enabled.load(std::memory_order_relaxed)) {
            sample = &phases[static_cast<size_t>(phase)];
            start = Clock::now();
        }
    }
    ~AdbTiming() {
        if (!sample)
            return;
        auto elapsed = std::chrono::duration_cast<std::chrono::microseconds>(Clock::now() - start);
        auto us = static_cast<uint64_t>(elapsed.count());
        sample->count.fetch_add(1, std::memory_order_relaxed);
        sample->total.fetch_add(us, std::memory_order_relaxed);
        auto max = sample->maximum.load(std::memory_order_relaxed);
        while (max < us &&
               !sample->maximum.compare_exchange_weak(max, us, std::memory_order_relaxed)) {
        }
    }
    static void Write(std::ostream &out) {
        constexpr std::array names{"host", "shell", "directory",    "file",        "cli",
                                   "apps", "icons", "manager_open", "manager_xaml"};
        static_assert(names.size() == phases.size());
        for (size_t i = 0; i < names.size(); ++i) {
            auto const &values = phases[i];
            out << "adb_" << names[i] << "_count=" << values.count.load() << "\n"
                << "adb_" << names[i] << "_total_us=" << values.total.load() << "\n"
                << "adb_" << names[i] << "_max_us=" << values.maximum.load() << "\n";
        }
    }

  private:
    Sample *sample = nullptr;
    Clock::time_point start;
};
} // namespace core
