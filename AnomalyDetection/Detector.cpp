#include "Detector.h"

#include <algorithm>
#include <cmath>
#include <deque>
#include <map>
#include <set>
#include <span>
#include <string_view>
#include <tuple>
#include <utility>

namespace {

struct Rule {
    std::string_view metric;
    double trigger;
    double recovery;
    int trigger_count;
    MeasurementUnit unit = MeasurementUnit::percent;
    bool falling = false;
};

constexpr Rule cpu_rule{"cpu_usage", 90, 80, 5};
constexpr Rule disk_rule{"disk_usage", 95, 90, 3};
constexpr Rule peer_rule{"cpu_above_peers", 30, 15, 5, MeasurementUnit::percentage_points};
constexpr Rule history_rule{"cpu_above_history", 25, 10, 5, MeasurementUnit::percentage_points};
constexpr Rule memory_rule{"memory_pressure", 90, 85, 5};
constexpr Rule gpu_usage_rule{"gpu_usage", 95, 85, 5};
constexpr Rule gpu_temperature_rule{"gpu_temperature", 85, 80, 5, MeasurementUnit::celsius};
constexpr std::uint64_t memory_trigger_bytes = 1024ull * 1024 * 1024;
constexpr std::uint64_t memory_recovery_bytes = 1536ull * 1024 * 1024;
constexpr int recovery_count = 3;
constexpr std::size_t minimum_peers = 3;
constexpr std::size_t history_size = 60;
constexpr double bytes_per_mib = 1024.0 * 1024;

struct RateRules {
    std::string_view increase;
    double minimum_increase;
    std::string_view decrease;
};

constexpr RateRules disk_read{"disk_read_spike", 25, {}};
constexpr RateRules disk_write{"disk_write_spike", 25, {}};
constexpr RateRules net_upload{"network_upload_spike", 2, "network_upload_drop"};
constexpr RateRules net_download{"network_download_spike", 2, "network_download_drop"};
constexpr double minimum_active_network_rate = 1;

template<class Value>
Value historyMedian(const std::deque<Value>& history) {
    std::vector<Value> sorted(history.begin(), history.end());
    std::sort(sorted.begin(), sorted.end());
    return (sorted[(sorted.size() - 1) / 2] + sorted[sorted.size() / 2]) / 2;
}

struct State {
    bool active = false;
    int count = 0;
    std::uint64_t first_at_ms = 0;
    std::optional<std::uint64_t> last_second;

    bool update(std::uint64_t timestamp, bool qualifies, int required) {
        const auto second = timestamp / 1000;
        if (!last_second || *last_second + 1 != second) {
            count = 0;
        }
        last_second = second;

        if (!qualifies) {
            count = 0;
            return false;
        }
        if (count == 0) {
            first_at_ms = timestamp;
        }
        if (++count < required) {
            return false;
        }
        active = !active;
        count = 0;
        return true;
    }
};

bool validPercent(std::optional<float> value) {
    return value && std::isfinite(*value) && *value >= 0 && *value <= 100;
}

class Detector {
public:
    void evaluate(std::span<const Sample> bucket) {
        std::map<std::string_view, const Sample*> latest;
        for (const auto& sample : bucket) {
            latest[sample.pc_id] = &sample;
        }
        // Keep the sorted CPU observations for this second. Removing one observation
        // shifts the median indices past that observation, without sorting per PC.
        std::vector<std::pair<float, std::string_view>> observed;
        for (const auto& [pc_id, sample] : latest) {
            if (const auto usage = sample->metric.cpu.cpu_usage; validPercent(usage)) {
                observed.emplace_back(*usage, pc_id);
            }
        }
        std::sort(observed.begin(), observed.end());
        for (std::size_t index = 0; index < observed.size(); ++index) {
            const auto [usage, pc_id] = observed[index];
            const Sample& sample = *latest.at(pc_id);
            observe(sample, cpu_rule, "cpu", usage);
            observeCpuHistory(sample, usage);
            const auto peer_count = observed.size() - 1;
            if (peer_count >= minimum_peers) {
                const auto peerValue = [&](std::size_t peer_index) {
                    return observed[peer_index + (peer_index >= index)].first;
                };
                const float median = (peerValue((peer_count - 1) / 2) + peerValue(peer_count / 2)) / 2;
                observe(sample, peer_rule, "cpu", usage - median,
                        CpuBaselineEvidence{BaselineScope::peers, usage, median, peer_count});
            }
        }
        for (const auto& [pc_id, sample] : latest) {
            const auto& memory = sample->metric.memory;
            if (validPercent(memory.memory_usage) && memory.memory_available) {
                observe(*sample, memory_rule, "memory", *memory.memory_usage, std::nullopt,
                        memory.memory_available);
            }
            if (const auto& volumes = sample->metric.disk.volumes) {
                std::map<std::string_view, float> valid_volumes;
                for (const auto& volume : *volumes) {
                    if (validPercent(volume.disk_usage)) {
                        valid_volumes[volume.volume_id] = *volume.disk_usage;
                    }
                }
                for (const auto& [volume_id, usage] : valid_volumes) {
                    observe(*sample, disk_rule, volume_id, usage);
                }
            }
            observeDeviceMetrics(*sample);
            observeCombinedPressure(*sample);
        }
    }

    std::vector<AnomalyEvent> events;

private:
    void observeDeviceMetrics(const Sample& sample) {
        if (const auto& disks = sample.metric.disk.physical_disks) {
            std::map<std::string_view, const DiskIo*> by_id;
            for (const auto& disk : *disks) {
                if (!disk.disk_id.empty()) {
                    by_id[disk.disk_id] = &disk;
                }
            }
            for (const auto& [id, disk] : by_id) {
                observeRate(sample, disk_read, id, disk->disk_read_rate);
                observeRate(sample, disk_write, id, disk->disk_write_rate);
            }
        }
        if (const auto& gpus = sample.metric.gpus) {
            std::map<std::string_view, const GpuMetric*> by_id;
            for (const auto& gpu : *gpus) {
                if (!gpu.gpu_id.empty()) {
                    by_id[gpu.gpu_id] = &gpu;
                }
            }
            for (const auto& [id, gpu] : by_id) {
                if (validPercent(gpu->gpu_usage)) {
                    observe(sample, gpu_usage_rule, id, *gpu->gpu_usage);
                }
                // A zero GPU temperature can represent an unavailable measurement.
                if (const auto t = gpu->temperature; t && std::isfinite(*t) && *t > 0) {
                    observe(sample, gpu_temperature_rule, id, *t);
                }
            }
        }
        observeRate(sample, net_upload, "network", sample.metric.network.upload_rate);
        observeRate(sample, net_download, "network", sample.metric.network.download_rate);
    }

    void observeRate(const Sample& sample, const RateRules& rules, std::string_view resource,
                     std::optional<std::uint64_t> bytes) {
        if (!bytes) {
            return;
        }
        auto& history = rate_history_[{sample.pc_id, rules.increase, std::string(resource)}];
        const double rate = static_cast<double>(*bytes) / bytes_per_mib;
        if (history.size() < history_size) {
            history.push_back(rate);
            return;
        }

        const double median = historyMedian(history);
        const double high_threshold = (std::max)(median * 2, median + rules.minimum_increase);
        const double high_recovery = (std::max)(median * 1.25, median + rules.minimum_increase / 2);
        const Rule increase{rules.increase, high_threshold, high_recovery, 5, MeasurementUnit::mebibytes_per_second};
        const bool increase_active = observe(sample, increase, resource, rate, std::nullopt, std::nullopt, median);
        bool decrease_active = false;
        bool below_normal = false;
        if (!rules.decrease.empty() && median >= minimum_active_network_rate) {
            const Rule decrease{rules.decrease, median * 0.25, median * 0.6, 5,
                                MeasurementUnit::mebibytes_per_second, true};
            decrease_active = observe(sample, decrease, resource, rate, std::nullopt, std::nullopt, median);
            below_normal = rate <= decrease.trigger;
        }
        if (!increase_active && !decrease_active && !below_normal && rate < high_threshold) {
            history.pop_front();
            history.push_back(rate);
        }
    }

    bool isActive(const std::string& pc_id, const Rule& rule, std::string_view resource) const {
        const auto state = states_.find({pc_id, rule.metric, std::string(resource)});
        return state != states_.end() && state->second.active;
    }

    void observeCombinedPressure(const Sample& sample) {
        const bool cpu_active = isActive(sample.pc_id, cpu_rule, "cpu");
        const bool memory_active = isActive(sample.pc_id, memory_rule, "memory");
        const bool combined_active = cpu_active && memory_active;
        if (combined_active == overlapping_pcs_.contains(sample.pc_id)) {
            return;
        }

        const auto cpu = sample.metric.cpu.cpu_usage;
        const auto& memory = sample.metric.memory;
        if (combined_active) {
            // Confirm both readings in this bucket before opening a combined event.
            if (!validPercent(cpu) || !validPercent(memory.memory_usage) || !memory.memory_available) {
                return;
            }
            overlapping_pcs_.insert(sample.pc_id);
        } else {
            overlapping_pcs_.erase(sample.pc_id);
        }
        const auto timestamp = *sample.metric.timestamp;
        events.push_back({sample.pc_id, "cpu_memory_pressure", "cpu_memory", combined_active,
                          timestamp, timestamp, std::nullopt, std::nullopt, std::nullopt,
                          CombinedEvidence{cpu_active, memory_active, validPercent(cpu) ? cpu : std::nullopt,
                              validPercent(memory.memory_usage) ? memory.memory_usage : std::nullopt,
                              memory.memory_available}});
    }

    void observeCpuHistory(const Sample& sample, float usage) {
        auto& history = cpu_history_[sample.pc_id];
        if (history.size() < history_size) {
            if (usage < cpu_rule.trigger) {
                history.push_back(usage);
            }
            return;
        }

        const float median = historyMedian(history);
        const float deviation = usage - median;
        const bool active = observe(sample, history_rule, "cpu", deviation,
                                    CpuBaselineEvidence{BaselineScope::pc_history, usage, median, history.size()});
        // An ongoing or suspected spike must not raise its own baseline.
        if (!active && deviation < history_rule.trigger && usage < cpu_rule.trigger) {
            history.pop_front();
            history.push_back(usage);
        }
    }

    bool observe(const Sample& sample, const Rule& rule, std::string_view resource, double value,
                 std::optional<CpuBaselineEvidence> baseline = std::nullopt,
                 std::optional<std::uint64_t> memory_available = std::nullopt,
                 std::optional<double> rate_baseline = std::nullopt) {
        const auto timestamp = *sample.metric.timestamp;
        auto& state = states_[{sample.pc_id, rule.metric, std::string(resource)}];
        const int required = state.active ? recovery_count : rule.trigger_count;
        const double threshold = state.active ? rule.recovery : rule.trigger;
        const bool at_least = state.active == rule.falling;
        bool qualifies = at_least ? value >= threshold : value <= threshold;
        std::optional<MemoryEvidence> memory;
        if (memory_available) {
            const auto available_threshold = state.active ? memory_recovery_bytes : memory_trigger_bytes;
            memory = MemoryEvidence{*memory_available, available_threshold};
            if (state.active) {
                qualifies = qualifies || *memory_available >= available_threshold;
            } else {
                qualifies = qualifies && *memory_available <= available_threshold;
            }
        }
        if (state.update(timestamp, qualifies, required)) {
            events.push_back({sample.pc_id, rule.metric, std::string(resource), state.active, timestamp,
                              state.first_at_ms, RuleMeasurement{value, threshold, required, rule.unit,
                                                                 at_least, rate_baseline},
                              baseline, memory, std::nullopt});
        }
        return state.active;
    }

    std::map<std::tuple<std::string, std::string_view, std::string>, State> states_;
    std::map<std::string, std::deque<float>> cpu_history_;
    std::map<std::tuple<std::string, std::string_view, std::string>, std::deque<double>> rate_history_;
    std::set<std::string> overlapping_pcs_;
};

} // namespace

std::vector<AnomalyEvent> replay(std::vector<Sample> samples,
    const std::function<void(std::uint64_t, std::span<const Sample>)>& before_bucket,
    const std::function<void(const AnomalyEvent&)>& on_event) {
    std::stable_sort(samples.begin(), samples.end(), [](const Sample& left, const Sample& right) {
        return *left.metric.timestamp < *right.metric.timestamp;
    });
    Detector detector;
    const std::span<const Sample> all(samples);
    for (std::size_t start = 0; start < all.size();) {
        std::size_t end = start + 1;
        const auto second = *all[start].metric.timestamp / 1000;
        while (end < all.size() && *all[end].metric.timestamp / 1000 == second) {
            ++end;
        }
        const auto bucket = all.subspan(start, end - start);
        if (before_bucket) {
            before_bucket(second, bucket);
        }
        const auto previous_events = detector.events.size();
        detector.evaluate(bucket);
        if (on_event) {
            for (const auto& event : std::span<const AnomalyEvent>(detector.events).subspan(previous_events)) {
                on_event(event);
            }
        }
        start = end;
    }
    return std::move(detector.events);
}

void monitorLive(const std::function<std::optional<Sample>()>& next_sample,
    const std::function<void(const Sample&)>& on_sample,
    const std::function<void(const AnomalyEvent&)>& on_event) {
    Detector detector;
    std::optional<std::uint64_t> last_second;
    while (const auto sample = next_sample()) {
        const auto second = *sample->metric.timestamp / 1000;
        if (last_second && second <= *last_second) {
            continue;
        }
        last_second = second;
        on_sample(*sample);
        detector.evaluate(std::span<const Sample>(&*sample, 1));
        for (const auto& event : detector.events) {
            on_event(event);
        }
        detector.events.clear();
    }
}
