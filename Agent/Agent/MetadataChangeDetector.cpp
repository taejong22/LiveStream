#include "MetadataChangeDetector.h"

#include <algorithm>
#include <utility>

namespace {

template<typename T>
bool mergeKnown(std::optional<T>& previous, const std::optional<T>& current) {
    if (!current) {
        return false;
    }
    const bool changed = previous != current;
    previous = current;
    return changed;
}

bool mergeAddresses(std::optional<std::vector<std::string>>& previous,
    const std::optional<std::vector<std::string>>& current) {
    if (!current) {
        return false;
    }
    if (previous && std::is_permutation(
        previous->begin(), previous->end(), current->begin(), current->end())) {
        return false;
    }
    previous = current;
    return true;
}

template<typename T, typename Merge>
bool mergeInventory(std::optional<std::vector<T>>& previous,
    const std::optional<std::vector<T>>& current, bool complete, std::string T::*id, Merge merge) {
    if (!complete || !current) {
        return false;
    }

    auto next = *current;
    const auto compare = [id](const T& a, const T& b) { return a.*id < b.*id; };
    std::sort(next.begin(), next.end(), compare);
    if (std::adjacent_find(next.begin(), next.end(), [id](const T& a, const T& b) {
        return a.*id == b.*id;
    }) != next.end()) {
        return false;
    }

    if (!previous) {
        previous = std::move(next);
        return true;
    }

    bool changed = previous->size() != next.size();
    for (auto& device : next) {
        const auto old = std::lower_bound(previous->begin(), previous->end(), device, compare);
        if (old == previous->end() || (*old).*id != device.*id) {
            changed = true;
            continue;
        }

        // Retain the most recent successful properties for devices still present.
        T merged = *old;
        changed |= merge(merged, device);
        device = std::move(merged);
    }

    previous = std::move(next);
    return changed;
}

} // namespace

bool MetadataChangeDetector::update(const WinMetadataCollector::Snapshot& snapshot) {
    const auto& current = snapshot.metadata;
    bool changed = false;
    if (current.os_type != OperatingSystem::Unknown) {
        changed = baseline.os_type != current.os_type;
        baseline.os_type = current.os_type;
    }
    changed |= mergeKnown(baseline.cpu_model, current.cpu_model);
    changed |= mergeKnown(baseline.logical_processor_count, current.logical_processor_count);
    changed |= mergeKnown(baseline.total_memory, current.total_memory);
    changed |= mergeKnown(baseline.os_version, current.os_version);

    changed |= mergeInventory(baseline.disks, current.disks, snapshot.disks_complete, &DiskInfo::disk_id,
        [](DiskInfo& previous, const DiskInfo& next) {
            bool changed = mergeKnown(previous.disk_model, next.disk_model);
            changed |= mergeKnown(previous.total_capacity, next.total_capacity);
            changed |= mergeKnown(previous.disk_type, next.disk_type);
            return changed;
        });

    changed |= mergeInventory(baseline.gpus, current.gpus, snapshot.gpus_complete, &GpuInfo::gpu_id,
        [](GpuInfo& previous, const GpuInfo& next) {
            bool changed = mergeKnown(previous.gpu_model, next.gpu_model);
            changed |= mergeKnown(previous.driver_version, next.driver_version);
            changed |= mergeKnown(previous.memory_total, next.memory_total);
            return changed;
        });

    changed |= mergeInventory(baseline.network_interfaces,
        current.network_interfaces, snapshot.network_complete, &NetworkAdapter::interface_id,
        [&](NetworkAdapter& previous, const NetworkAdapter& next) {
            bool changed = false;
            if (snapshot.adapters_without_ip.contains(next.interface_id)) {
                changed = previous.ip_address.has_value();
                previous.ip_address.reset();
            } else {
                changed = mergeKnown(previous.ip_address, next.ip_address);
            }

            changed |= mergeKnown(previous.mac_address, next.mac_address);
            changed |= mergeKnown(previous.network_interface_name, next.network_interface_name);
            changed |= mergeKnown(previous.link_speed, next.link_speed);
            changed |= mergeAddresses(previous.gateways, next.gateways);
            changed |= mergeAddresses(previous.dns_servers, next.dns_servers);
            return changed;
        });
    return std::exchange(initialized, true) && changed;
}
