#include <winsock2.h>
#include <ws2tcpip.h>

#include "Collector/Win/WinMetricCollector.h"
#include "Collector/Win/WinDeviceId.h"

#include <cfgmgr32.h>
#include <initguid.h>
#include <iphlpapi.h>
#include <pdhmsg.h>
#include <setupapi.h>
#include <winioctl.h>

#include <array>
#include <cmath>
#include <limits>
#include <memory>
#include <string_view>
#include <utility>

#pragma comment(lib, "iphlpapi.lib")
#pragma comment(lib, "pdh.lib")
#pragma comment(lib, "setupapi.lib")

namespace {

bool validCounter(DWORD status) {
    return status == PDH_CSTATUS_VALID_DATA || status == PDH_CSTATUS_NEW_DATA;
}

std::optional<std::uint64_t> counterDelta(
    std::optional<std::uint64_t> current, std::optional<std::uint64_t> previous) {
    if (!current || !previous || *current < *previous) {
        return std::nullopt;
    }
    return *current - *previous;
}

std::optional<std::uint64_t> bytesPerSecond(
    std::optional<std::uint64_t> bytes, std::chrono::duration<double> elapsed) {
    if (!bytes || elapsed.count() <= 0) {
        return std::nullopt;
    }

    const double rate = static_cast<double>(*bytes) / elapsed.count();
    if (!std::isfinite(rate) || rate >= std::ldexp(1.0, 64)) {
        return std::nullopt;
    }
    return static_cast<std::uint64_t>(rate);
}

std::optional<float> usedPercent(std::uint64_t total, std::uint64_t available) {
    if (total == 0 || available > total) {
        return std::nullopt;
    }
    return static_cast<float>(100.0 * static_cast<double>(total - available) / total);
}

MemoryMetric collectMemory() {
    MemoryMetric metric{};
    MEMORYSTATUSEX status{};
    status.dwLength = sizeof(status);
    if (!GlobalMemoryStatusEx(&status)) {
        return metric;
    }
    metric.memory_available = status.ullAvailPhys;
    metric.memory_usage = usedPercent(status.ullTotalPhys, status.ullAvailPhys);
    if (status.ullTotalPhys >= status.ullAvailPhys) {
        metric.memory_used = status.ullTotalPhys - status.ullAvailPhys;
    }
    return metric;
}

std::optional<DWORD> physicalDiskNumber(std::wstring_view instance) {
    DWORD number = 0;
    std::size_t digits = 0;
    for (const wchar_t character : instance) {
        if (character < L'0' || character > L'9') {
            break;
        }
        const auto digit = static_cast<DWORD>(character - L'0');
        if (number > ((std::numeric_limits<DWORD>::max)() - digit) / 10) {
            return std::nullopt;
        }
        number = number * 10 + digit;
        ++digits;
    }
    if (digits == 0 || (digits < instance.size() && instance[digits] != L' ')) {
        return std::nullopt;
    }
    return number;
}

using DiskValues = std::unordered_map<DWORD, std::optional<std::uint64_t>>;

DiskValues collectDiskValues(PDH_HCOUNTER counter) {
    if (!counter) {
        return {};
    }

    for (int attempt = 0; attempt < 3; ++attempt) {
        DWORD size = 0;
        DWORD count = 0;
        if (PdhGetRawCounterArrayW(counter, &size, &count, nullptr) != PDH_MORE_DATA || !size) {
            return {};
        }
        std::vector<PDH_RAW_COUNTER_ITEM_W> buffer((size - 1) / sizeof(PDH_RAW_COUNTER_ITEM_W) + 1);
        const auto status = PdhGetRawCounterArrayW(counter, &size, &count, buffer.data());
        if (status == PDH_MORE_DATA) {
            continue;
        }
        if (status != ERROR_SUCCESS || count > buffer.size()) {
            return {};
        }

        DiskValues values;
        for (DWORD index = 0; index < count; ++index) {
            const auto& item = buffer[index];
            const auto number = item.szName ? physicalDiskNumber(item.szName) : std::nullopt;
            if (!number) {
                continue;
            }
            std::optional<std::uint64_t> value;
            if (validCounter(item.RawValue.CStatus)) {
                value = static_cast<std::uint64_t>(item.RawValue.FirstValue);
            }
            const auto [entry, inserted] = values.emplace(*number, value);
            if (!inserted) {
                entry->second.reset();
            }
        }
        return values;
    }
    return {};
}

struct DiskDevice {
    std::string id;
    std::optional<DWORD> number;
};

std::optional<DiskDevice> readDiskDevice(HDEVINFO devices, SP_DEVICE_INTERFACE_DATA& interface_data) {
    SP_DEVINFO_DATA device{};
    device.cbSize = sizeof(device);
    DWORD size = 0;
    if (SetupDiGetDeviceInterfaceDetailW(devices, &interface_data, nullptr, 0, &size, &device)
        || GetLastError() != ERROR_INSUFFICIENT_BUFFER || size < sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_W)) {
        return std::nullopt;
    }

    std::array<wchar_t, MAX_DEVICE_ID_LEN> instance_id{};
    if (!SetupDiGetDeviceInstanceIdW(devices, &device, instance_id.data(),
        static_cast<DWORD>(instance_id.size()), nullptr)) {
        return std::nullopt;
    }
    auto id = deviceInstanceId(instance_id.data());
    if (!id) {
        return std::nullopt;
    }
    DiskDevice result{std::move(*id), std::nullopt};

    const auto storage = std::make_unique<std::byte[]>(size);
    auto* detail = reinterpret_cast<SP_DEVICE_INTERFACE_DETAIL_DATA_W*>(storage.get());
    detail->cbSize = sizeof(*detail);
    if (!SetupDiGetDeviceInterfaceDetailW(devices, &interface_data, detail, size, nullptr, nullptr)) {
        return result;
    }

    const HANDLE disk = CreateFileW(detail->DevicePath, 0, FILE_SHARE_READ | FILE_SHARE_WRITE,
        nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (disk == INVALID_HANDLE_VALUE) {
        return result;
    }
    const std::unique_ptr<void, decltype(&CloseHandle)> disk_handle(disk, CloseHandle);

    STORAGE_DEVICE_NUMBER number{};
    DWORD returned = 0;
    if (DeviceIoControl(disk, IOCTL_STORAGE_GET_DEVICE_NUMBER, nullptr, 0,
        &number, sizeof(number), &returned, nullptr)
        && returned >= sizeof(number) && number.DeviceType == FILE_DEVICE_DISK) {
        result.number = number.DeviceNumber;
    }
    return result;
}

std::optional<std::vector<DiskDevice>> enumerateDisks() {
    const HDEVINFO devices = SetupDiGetClassDevsW(&GUID_DEVINTERFACE_DISK, nullptr, nullptr,
        DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
    if (devices == INVALID_HANDLE_VALUE) {
        return std::nullopt;
    }
    const std::unique_ptr<void, decltype(&SetupDiDestroyDeviceInfoList)> device_set(
        devices, SetupDiDestroyDeviceInfoList);

    std::vector<DiskDevice> result;
    bool missing_id = false;
    for (DWORD index = 0;; ++index) {
        SP_DEVICE_INTERFACE_DATA interface_data{};
        interface_data.cbSize = sizeof(interface_data);
        if (!SetupDiEnumDeviceInterfaces(devices, nullptr, &GUID_DEVINTERFACE_DISK, index, &interface_data)) {
            if (result.empty() && (GetLastError() != ERROR_NO_MORE_ITEMS || missing_id)) {
                return std::nullopt;
            }
            return result;
        }
        if (auto disk = readDiskDevice(devices, interface_data)) {
            result.push_back(std::move(*disk));
        } else {
            missing_id = true;
        }
    }
}

std::optional<float> volumeUsage(const char* path) {
    using GetSpace = HRESULT (WINAPI*)(LPCSTR, DISK_SPACE_INFORMATION*);
    static const auto get_space = reinterpret_cast<GetSpace>(
        GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "GetDiskSpaceInformationA"));
    DISK_SPACE_INFORMATION space{};
    if (!get_space || FAILED(get_space(path, &space))) {
        return std::nullopt;
    }
    return usedPercent(space.ActualTotalAllocationUnits, space.ActualAvailableAllocationUnits);
}

std::optional<std::vector<VolumeMetric>> collectVolumes() {
    std::array<char, MAX_PATH> path{};
    const HANDLE search = FindFirstVolumeA(path.data(), static_cast<DWORD>(path.size()));
    if (search == INVALID_HANDLE_VALUE) {
        if (GetLastError() == ERROR_NO_MORE_FILES) {
            return std::vector<VolumeMetric>{};
        }
        return std::nullopt;
    }
    const std::unique_ptr<void, decltype(&FindVolumeClose)> volume_search(search, FindVolumeClose);

    std::vector<VolumeMetric> volumes;
    do {
        const UINT type = GetDriveTypeA(path.data());
        if (type == DRIVE_FIXED || type == DRIVE_REMOVABLE) {
            volumes.push_back({path.data(), volumeUsage(path.data())});
        }
    } while (FindNextVolumeA(search, path.data(), static_cast<DWORD>(path.size())));
    if (volumes.empty() && GetLastError() != ERROR_NO_MORE_FILES) {
        return std::nullopt;
    }
    return volumes;
}

} // namespace

WinMetricCollector::WinMetricCollector() {
    if (PdhOpenQueryW(nullptr, 0, &query) != ERROR_SUCCESS) {
        query = nullptr;
        return;
    }

    if (PdhAddEnglishCounterW(query, L"\\Processor Information(_Total)\\% Processor Time",
        0, &cpu_counter) != ERROR_SUCCESS) {
        cpu_counter = nullptr;
    }
    if (PdhAddEnglishCounterW(query, L"\\PhysicalDisk(*)\\Disk Read Bytes/sec",
        0, &disk_read_counter) != ERROR_SUCCESS) {
        disk_read_counter = nullptr;
    }
    if (PdhAddEnglishCounterW(query, L"\\PhysicalDisk(*)\\Disk Write Bytes/sec",
        0, &disk_write_counter) != ERROR_SUCCESS) {
        disk_write_counter = nullptr;
    }
}

WinMetricCollector::~WinMetricCollector() {
    if (query) {
        PdhCloseQuery(query);
    }
}

void WinMetricCollector::collectCpu(CpuMetric& metric, bool counters_available) {
    PDH_RAW_COUNTER current{};
    if (!counters_available || !cpu_counter
        || PdhGetRawCounterValue(cpu_counter, nullptr, &current) != ERROR_SUCCESS
        || !validCounter(current.CStatus)) {
        previous_cpu.reset();
        return;
    }

    if (previous_cpu && current.FirstValue >= previous_cpu->FirstValue
        && current.SecondValue > previous_cpu->SecondValue) {
        PDH_FMT_COUNTERVALUE value{};
        if (PdhCalculateCounterFromRawValue(cpu_counter, PDH_FMT_DOUBLE | PDH_FMT_NOCAP100,
            &current, &*previous_cpu, &value) == ERROR_SUCCESS && validCounter(value.CStatus)
            && value.doubleValue >= 0 && value.doubleValue <= 100) {
            metric.cpu_usage = static_cast<float>(value.doubleValue);
        }
    }
    previous_cpu = current;
}

std::optional<std::vector<DiskIo>> WinMetricCollector::collectDisks(
    bool counters_available, Clock::time_point measured_at) {
    const auto devices = enumerateDisks();
    if (!devices) {
        previous_disks.clear();
        return std::nullopt;
    }

    const auto read = counters_available ? collectDiskValues(disk_read_counter) : DiskValues{};
    const auto write = counters_available ? collectDiskValues(disk_write_counter) : DiskValues{};
    const std::chrono::duration<double> elapsed = measured_at - previous_disk_time;
    std::unordered_map<std::string, DiskSample> current_disks;
    std::vector<DiskIo> metrics;
    for (const auto& device : *devices) {
        DiskIo disk{};
        disk.disk_id = device.id;
        if (device.number) {
            DiskSample sample{*device.number, {}};
            if (const auto value = read.find(sample.number); value != read.end()) {
                sample.counters.read = value->second;
            }
            if (const auto value = write.find(sample.number); value != write.end()) {
                sample.counters.written = value->second;
            }
            const auto previous = previous_disks.find(device.id);
            if (previous != previous_disks.end() && previous->second.number == sample.number) {
                const auto& baseline = previous->second.counters;
                disk.disk_read_rate = bytesPerSecond(counterDelta(sample.counters.read, baseline.read), elapsed);
                disk.disk_write_rate = bytesPerSecond(counterDelta(sample.counters.written, baseline.written), elapsed);
            }
            current_disks.emplace(device.id, sample);
        }
        metrics.push_back(std::move(disk));
    }
    previous_disks = std::move(current_disks);
    previous_disk_time = measured_at;
    return metrics;
}

void WinMetricCollector::collectNetwork(NetworkMetric& metric) {
    MIB_IF_TABLE2* table = nullptr;
    if (GetIfTable2(&table) != NO_ERROR || !table) {
        previous_network.reset();
        return;
    }
    const std::unique_ptr<MIB_IF_TABLE2, decltype(&FreeMibTable)> interfaces(table, FreeMibTable);
    NetworkSample current{Clock::now(), {}};
    for (ULONG index = 0; index < interfaces->NumEntries; ++index) {
        const auto& entry = interfaces->Table[index];
        current.interfaces.emplace(entry.InterfaceLuid.Value, ByteCounters{entry.InOctets, entry.OutOctets});
    }

    if (previous_network && current.interfaces.size() == previous_network->interfaces.size()) {
        const auto sum_deltas = [&](auto counter) -> std::optional<std::uint64_t> {
            std::uint64_t bytes = 0;
            for (const auto& [id, counters] : current.interfaces) {
                const auto previous = previous_network->interfaces.find(id);
                if (previous == previous_network->interfaces.end()) {
                    return std::nullopt;
                }
                const auto delta = counterDelta(counters.*counter, previous->second.*counter);
                if (!delta || *delta > (std::numeric_limits<std::uint64_t>::max)() - bytes) {
                    return std::nullopt;
                }
                bytes += *delta;
            }
            return bytes;
        };

        const std::chrono::duration<double> elapsed = current.timestamp - previous_network->timestamp;
        metric.upload_rate = bytesPerSecond(sum_deltas(&ByteCounters::written), elapsed);
        metric.download_rate = bytesPerSecond(sum_deltas(&ByteCounters::read), elapsed);
    }
    previous_network = std::move(current);
}

Metric WinMetricCollector::collectMetric() {
    Metric metric{};
    const auto epoch = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::system_clock::now().time_since_epoch());
    if (epoch.count() >= 0) {
        metric.timestamp = static_cast<std::uint64_t>(epoch.count());
    }
    metric.system_uptime = GetTickCount64() / 1000;

    const bool counters_available = query && PdhCollectQueryData(query) == ERROR_SUCCESS;
    const auto counters_measured_at = Clock::now();
    collectCpu(metric.cpu, counters_available);
    metric.memory = collectMemory();
    metric.disk.physical_disks = collectDisks(counters_available, counters_measured_at);
    metric.disk.volumes = collectVolumes();
    collectNetwork(metric.network);
    optional_metrics.apply(metric);
    return metric;
}
