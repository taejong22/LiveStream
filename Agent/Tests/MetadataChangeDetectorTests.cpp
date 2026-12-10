#include "Agent/MetadataChangeDetector.h"
#include "Common/PayloadSerialization.h"

#include <algorithm>
#include <cstdlib>
#include <iostream>

namespace {

using Snapshot = WinMetadataCollector::Snapshot;

void check(bool condition, const char* message) {
    if (!condition) {
        std::cerr << "Failed: " << message << '\n';
        std::exit(EXIT_FAILURE);
    }
}

Snapshot registeredSnapshot() {
    Snapshot initial{};
    auto& metadata = initial.metadata;
    metadata.os_type = OperatingSystem::Windows;
    metadata.cpu_model = "CPU A";
    metadata.total_memory = 4096;
    metadata.disks = std::vector<DiskInfo>{{"disk-a", "Disk A"}, {"disk-b", "Disk B"}};
    metadata.gpus = std::vector<GpuInfo>{{"gpu-a", "GPU A", "driver-a"}};

    NetworkAdapter adapter{};
    adapter.interface_id = "adapter-a";
    adapter.ip_address = "192.0.2.10";
    adapter.dns_servers = std::vector<std::string>{"192.0.2.11", "192.0.2.12"};
    metadata.network_interfaces = std::vector<NetworkAdapter>{adapter};
    initial.disks_complete = true;
    initial.gpus_complete = true;
    initial.network_complete = true;
    return initial;
}

std::string serializeCurrent(const MetadataChangeDetector& detector) {
    const auto payload = PayloadSerialization::serializeMetadata(detector.currentMetadata());
    check(payload.has_value(), "merged metadata serializes successfully");
    return *payload;
}

void testInitialRegistrationAndTransientFailures() {
    MetadataChangeDetector detector;
    const auto initial = registeredSnapshot();
    check(!detector.update(initial), "successful initial registration establishes the baseline");
    const auto initial_payload = serializeCurrent(detector);
    check(PayloadSerialization::serializeMetadata(initial.metadata) == initial_payload,
        "initial registration serializes the known values, including Windows OS type");

    auto partial = initial;
    partial.metadata.os_type = OperatingSystem::Unknown;
    partial.metadata.cpu_model.reset();
    partial.metadata.total_memory.reset();
    partial.metadata.disks->pop_back();
    partial.disks_complete = false;
    partial.metadata.gpus->front().driver_version.reset();
    partial.metadata.network_interfaces->front().ip_address.reset();
    partial.metadata.network_interfaces->front().dns_servers.reset();
    check(!detector.update(partial) && serializeCurrent(detector) == initial_payload,
        "failed lookups retain known values in the published snapshot");
    check(!detector.update(initial) && serializeCurrent(detector) == initial_payload,
        "recovery to already published values is unchanged");

    auto reordered = initial;
    std::reverse(reordered.metadata.disks->begin(), reordered.metadata.disks->end());
    auto& dns = *reordered.metadata.network_interfaces->front().dns_servers;
    std::reverse(dns.begin(), dns.end());
    check(!detector.update(reordered) && serializeCurrent(detector) == initial_payload,
        "reordering devices or addresses leaves the published snapshot unchanged");
}

void testRecoveryFromInitialFailure() {
    MetadataChangeDetector detector;
    Snapshot snapshot{};
    snapshot.metadata.os_type = OperatingSystem::Windows;
    check(!detector.update(snapshot) && !detector.update(snapshot),
        "initial failure and repeated failure are not changes");
    const auto initial = PayloadSerialization::deserializeMetadata(serializeCurrent(detector));
    check(initial && initial->os_type == OperatingSystem::Windows && !initial->cpu_model && !initial->disks,
        "initial unknown values are published as null");

    snapshot.metadata.cpu_model = "recovered CPU";
    check(detector.update(snapshot) && !detector.update(snapshot),
        "first successful scalar lookup is reported once");
    check(detector.currentMetadata().cpu_model == "recovered CPU", "recovered scalar is published");

    snapshot.metadata.disks = std::vector<DiskInfo>{{"disk-a", "Disk A"}};
    check(!detector.update(snapshot) && !detector.currentMetadata().disks,
        "incomplete first inventory is not published as complete");
    snapshot.disks_complete = true;
    check(detector.update(snapshot) && !detector.update(snapshot),
        "first complete disk inventory after failure is reported once");

    snapshot.metadata.gpus = std::vector<GpuInfo>{};
    snapshot.gpus_complete = true;
    check(detector.update(snapshot) && detector.currentMetadata().gpus
        && detector.currentMetadata().gpus->empty(),
        "confirmed empty inventory is a recovery from an unavailable inventory");

    NetworkAdapter adapter{};
    adapter.interface_id = "adapter-a";
    snapshot.metadata.network_interfaces = std::vector<NetworkAdapter>{adapter};
    snapshot.network_complete = true;
    check(detector.update(snapshot), "first complete network inventory is reported");
    auto& nic = snapshot.metadata.network_interfaces->front();
    nic.ip_address = "2001:db8::1";
    check(detector.update(snapshot) && !detector.update(snapshot),
        "first valid adapter IP after initial property failure is reported once");
    nic.dns_servers = std::vector<std::string>{};
    check(detector.update(snapshot) && !detector.update(snapshot),
        "first known empty DNS list is distinguished from unavailable");

    const auto payload = serializeCurrent(detector);
    const auto decoded = PayloadSerialization::deserializeMetadata(payload);
    check(payload.find(R"("interface_id":"adapter-a")") != std::string::npos
        && decoded && decoded->network_interfaces && !decoded->network_interfaces->empty()
        && decoded->network_interfaces->front().interface_id == "adapter-a",
        "interface_id keeps the existing JSON name and C++ adapter identifier");
}

void testRealChangesAndMixedFailure() {
    MetadataChangeDetector detector;
    auto snapshot = registeredSnapshot();
    check(!detector.update(snapshot), "known initial snapshot is not a change");

    snapshot.metadata.total_memory.reset();
    snapshot.metadata.gpus->front().driver_version = "driver-b";
    snapshot.metadata.disks->pop_back();
    snapshot.disks_complete = false;
    check(detector.update(snapshot) && !detector.update(snapshot),
        "confirmed change still publishes when other fields fail");
    const auto published = PayloadSerialization::deserializeMetadata(serializeCurrent(detector));
    check(published && published->total_memory == 4096 && published->disks && published->gpus
        && published->disks->size() == 2 && !published->gpus->empty()
        && published->gpus->front().driver_version == "driver-b",
        "serialized snapshot combines confirmed changes and retained known values");

    snapshot.disks_complete = true;
    check(detector.update(snapshot) && detector.currentMetadata().disks
        && detector.currentMetadata().disks->size() == 1
        && !detector.update(snapshot), "confirmed removal is reported once and published");
    snapshot.metadata.disks->front() = {"disk-c", "Disk C"};
    check(detector.update(snapshot) && detector.currentMetadata().disks
        && !detector.currentMetadata().disks->empty() && detector.currentMetadata().disks->front().disk_id == "disk-c"
        && !detector.update(snapshot), "a replacement is detected even with the same count");

    auto& nic = snapshot.metadata.network_interfaces->front();
    nic.ip_address.reset();
    check(!detector.update(snapshot)
        && detector.currentMetadata().network_interfaces->front().ip_address == "192.0.2.10",
        "unavailable IP lookup does not clear a previously known value");
    snapshot.adapters_without_ip.insert(nic.interface_id);
    check(detector.update(snapshot) && !detector.currentMetadata().network_interfaces->front().ip_address
        && !detector.update(snapshot), "confirmed address removal clears the published IP once");
}

} // namespace

int main() {
    testInitialRegistrationAndTransientFailures();
    testRecoveryFromInitialFailure();
    testRealChangesAndMixedFailure();
    std::cout << "PASS: initial registration, failures, recovery, real changes, merged JSON, interface_id\n";
}
