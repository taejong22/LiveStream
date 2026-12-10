#include "Telemetry.h"
#include "../Agent/Common/PayloadSerialization.h"

#include <algorithm>
#include <cmath>
#include <string>
#include <unordered_set>
#include <utility>
#include <vector>

namespace Telemetry {
namespace {

constexpr std::size_t maxDeviceIdSize = 1024;
constexpr std::uint64_t maxClockSkewMs = 5 * 60 * 1000;

bool validDeviceId(std::string_view id) {
    return id.size() <= maxDeviceIdSize && id.find_first_not_of(' ') != std::string_view::npos
        && std::none_of(id.begin(), id.end(), [](unsigned char byte) {
            return byte < 0x20 || byte == 0x7F;
        });
}

template<typename Device>
bool validDeviceIds(const std::optional<std::vector<Device>>& devices, std::string Device::* idMember) {
    if (!devices) {
        return true;
    }
    std::unordered_set<std::string_view> identifiers;
    identifiers.reserve(devices->size());
    return std::all_of(devices->begin(), devices->end(), [&](const Device& device) {
        const auto& id = device.*idMember;
        return validDeviceId(id) && identifiers.emplace(id).second;
    });
}

bool percentage(std::optional<float> value) {
    return !value || (*value >= 0 && *value <= 100);
}

bool temperature(std::optional<float> value) {
    return !value || (*value >= -273.15f && *value <= 200);
}

bool latency(std::optional<float> value) {
    return !value || (std::isfinite(*value) && *value >= 0);
}

bool validMeasurementTime(const Metric& metric, std::uint64_t receivedAtMs) {
    if (!metric.timestamp || *metric.timestamp == 0) {
        return false;
    }
    const auto measuredAtMs = *metric.timestamp;
    const auto skew = measuredAtMs > receivedAtMs
        ? measuredAtMs - receivedAtMs : receivedAtMs - measuredAtMs;
    return skew <= maxClockSkewMs;
}

bool validMetric(const Metric& metric, std::uint64_t receivedAtMs) {
    if (!validMeasurementTime(metric, receivedAtMs)
        || !percentage(metric.cpu.cpu_usage) || !temperature(metric.cpu.cpu_temperature)
        || !percentage(metric.memory.memory_usage) || !percentage(metric.network.packet_loss)
        || !latency(metric.network.rtt) || !latency(metric.network.jitter)
        || !validDeviceIds(metric.disk.physical_disks, &DiskIo::disk_id)
        || !validDeviceIds(metric.disk.volumes, &VolumeMetric::volume_id)
        || !validDeviceIds(metric.gpus, &GpuMetric::gpu_id)) {
        return false;
    }
    const auto& volumes = metric.disk.volumes;
    const auto& gpus = metric.gpus;
    return (!volumes || std::all_of(volumes->begin(), volumes->end(), [](const VolumeMetric& volume) {
        return percentage(volume.disk_usage);
    })) && (!gpus || std::all_of(gpus->begin(), gpus->end(), [](const GpuMetric& gpu) {
        return percentage(gpu.gpu_usage) && temperature(gpu.temperature);
    }));
}

} // namespace

std::optional<Received<PcMetadata>> readMetadata(std::string_view body, std::uint64_t receivedAtMs) {
    auto metadata = PayloadSerialization::deserializeMetadata(body);
    if (!metadata || metadata->logical_processor_count == std::uint32_t{0}
        || !validDeviceIds(metadata->disks, &DiskInfo::disk_id)
        || !validDeviceIds(metadata->gpus, &GpuInfo::gpu_id)
        || !validDeviceIds(metadata->network_interfaces, &NetworkAdapter::interface_id)) {
        return std::nullopt;
    }
    return Received<PcMetadata>{std::move(*metadata), receivedAtMs};
}

std::optional<Received<Metric>> readMetric(std::string_view body, std::uint64_t receivedAtMs) {
    auto metric = PayloadSerialization::deserializeMetric(body);
    if (!metric || !validMetric(*metric, receivedAtMs)) {
        return std::nullopt;
    }
    return Received<Metric>{std::move(*metric), receivedAtMs};
}

} // namespace Telemetry
