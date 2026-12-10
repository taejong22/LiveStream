#pragma once

#include "../Agent/Common/Metric.h"

#include <functional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

struct Sample {
    std::string pc_id;
    Metric metric;
};

enum class BaselineScope { peers, pc_history };

struct CpuBaselineEvidence {
    BaselineScope scope;
    float cpu_usage;
    float median;
    std::size_t count;
};

struct MemoryEvidence {
    std::uint64_t available_bytes;
    std::uint64_t threshold_bytes;
};

enum class MeasurementUnit { percent, percentage_points, celsius, mebibytes_per_second };

struct RuleMeasurement {
    double observed;
    double threshold;
    int required_consecutive_samples;
    MeasurementUnit unit;
    bool at_least;
    std::optional<double> baseline;
};

struct CombinedEvidence {
    bool cpu_overload_active;
    bool memory_pressure_active;
    std::optional<float> cpu_usage;
    std::optional<float> memory_usage;
    std::optional<std::uint64_t> memory_available_bytes;
};

struct AnomalyEvent {
    std::string pc_id;
    std::string_view metric;
    std::string resource;
    bool opened;
    std::uint64_t timestamp_ms;
    std::uint64_t condition_since_ms;
    std::optional<RuleMeasurement> measurement;
    std::optional<CpuBaselineEvidence> cpu_baseline;
    std::optional<MemoryEvidence> memory;
    std::optional<CombinedEvidence> combined;
};

// Samples must have timestamps. The optional callbacks run before a one-second
// bucket is evaluated and after each event produced by that bucket.
std::vector<AnomalyEvent> replay(std::vector<Sample> samples,
    const std::function<void(std::uint64_t, std::span<const Sample>)>& before_bucket = {},
    const std::function<void(const AnomalyEvent&)>& on_event = {});

// Evaluate one PC's incoming observations immediately, using the first sample per second.
void monitorLive(const std::function<std::optional<Sample>()>& next_sample,
    const std::function<void(const Sample&)>& on_sample,
    const std::function<void(const AnomalyEvent&)>& on_event);
