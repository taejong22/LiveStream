#include "Collector/Win/WinMetadataCollector.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstring>
#include <limits>
#include <memory>
#include <string_view>
#include <utility>

#include <winsock2.h>
#include <ws2tcpip.h>
#include <Windows.h>
#include <cfgmgr32.h>
#include <d3dkmthk.h>
#include <dxgi.h>
#include <intrin.h>
#include <iphlpapi.h>
#include <setupapi.h>
#include <Wbemidl.h>
#include <winioctl.h>
#include <wrl/client.h>
#include <comdef.h>

#include "Collector/Win/WinDeviceId.h"

#pragma comment(lib, "dxgi.lib")
#pragma comment(lib, "gdi32.lib")
#pragma comment(lib, "iphlpapi.lib")
#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "oleaut32.lib")
#pragma comment(lib, "setupapi.lib")
#pragma comment(lib, "wbemuuid.lib")
#pragma comment(lib, "ws2_32.lib")

using Microsoft::WRL::ComPtr;

namespace {

class WmiQuery {
public:
    explicit WmiQuery(const wchar_t* statement) {
        if (FAILED(com_result) && com_result != RPC_E_CHANGED_MODE) {
            return;
        }

        ComPtr<IWbemLocator> locator;
        if (FAILED(CoCreateInstance(CLSID_WbemLocator, nullptr, CLSCTX_INPROC_SERVER,
            IID_PPV_ARGS(locator.GetAddressOf())))) {
            return;
        }

        using Bstr = std::unique_ptr<OLECHAR, decltype(&SysFreeString)>;
        const Bstr name_space(SysAllocString(L"ROOT\\CIMV2"), SysFreeString);
        const Bstr language(SysAllocString(L"WQL"), SysFreeString);
        const Bstr query(SysAllocString(statement), SysFreeString);
        if (!name_space || !language || !query) {
            return;
        }

        if (FAILED(locator->ConnectServer(name_space.get(), nullptr, nullptr, nullptr,
            WBEM_FLAG_CONNECT_USE_MAX_WAIT, nullptr, nullptr, services.GetAddressOf()))) {
            return;
        }
        if (FAILED(CoSetProxyBlanket(services.Get(), RPC_C_AUTHN_WINNT, RPC_C_AUTHZ_NONE,
            nullptr, RPC_C_AUTHN_LEVEL_CALL, RPC_C_IMP_LEVEL_IMPERSONATE, nullptr, EOAC_NONE))) {
            return;
        }
        if (FAILED(services->ExecQuery(language.get(), query.get(),
            WBEM_FLAG_FORWARD_ONLY | WBEM_FLAG_RETURN_IMMEDIATELY, nullptr,
            rows.GetAddressOf()))) {
            rows.Reset();
        }
    }

    WmiQuery(const WmiQuery&) = delete;
    WmiQuery& operator=(const WmiQuery&) = delete;

    ~WmiQuery() {
        rows.Reset();
        services.Reset();
        if (SUCCEEDED(com_result)) {
            CoUninitialize();
        }
    }

    ComPtr<IWbemClassObject> next() {
        ComPtr<IWbemClassObject> row;
        if (!rows) {
            return row;
        }

        constexpr LONG timeout_ms = 3000;
        ULONG returned = 0;
        const HRESULT result = rows->Next(timeout_ms, 1, row.GetAddressOf(), &returned);
        if (FAILED(result) || returned != 1 || !row) {
            complete = result == WBEM_S_FALSE && returned == 0;
            rows.Reset();
            return {};
        }
        return row;
    }

    bool completed() const {
        return complete;
    }

private:
    HRESULT com_result = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    ComPtr<IWbemServices> services;
    ComPtr<IEnumWbemClassObject> rows;
    bool complete = false;
};

std::optional<std::string> toUtf8(std::wstring_view value) {
    if (value.empty() || value.size() > static_cast<std::size_t>((std::numeric_limits<int>::max)())) {
        return std::nullopt;
    }

    const auto length = static_cast<int>(value.size());
    const int size = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, value.data(), length,
        nullptr, 0, nullptr, nullptr);
    if (size <= 0) {
        return std::nullopt;
    }

    std::string result(size, '\0');
    if (WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, value.data(), length,
        result.data(), size, nullptr, nullptr) != size) {
        return std::nullopt;
    }
    return result;
}

std::optional<std::wstring> readWmiString(IWbemClassObject& row, const wchar_t* property) {
    _variant_t value;
    if (FAILED(row.Get(property, 0, &value, nullptr, nullptr))
        || value.vt != VT_BSTR || !value.bstrVal) {
        return std::nullopt;
    }
    const auto length = SysStringLen(value.bstrVal);
    if (!length) {
        return std::nullopt;
    }
    return std::wstring(value.bstrVal, length);
}

std::optional<std::string> readWmiText(IWbemClassObject& row, const wchar_t* property) {
    const auto value = readWmiString(row, property);
    return value ? toUtf8(*value) : std::nullopt;
}

std::optional<DiskType> readDiskType(HANDLE disk) {
    STORAGE_PROPERTY_QUERY query{};
    query.PropertyId = StorageDeviceProperty;
    query.QueryType = PropertyStandardQuery;

    // Only the fixed portion, including BusType, is needed.
    std::array<BYTE, 1024> buffer{};
    DWORD returned = 0;
    if (!DeviceIoControl(disk, IOCTL_STORAGE_QUERY_PROPERTY, &query, sizeof(query),
        buffer.data(), static_cast<DWORD>(buffer.size()), &returned, nullptr)
        || returned < offsetof(STORAGE_DEVICE_DESCRIPTOR, RawDeviceProperties)) {
        return std::nullopt;
    }
    STORAGE_BUS_TYPE bus{};
    std::memcpy(&bus, buffer.data() + offsetof(STORAGE_DEVICE_DESCRIPTOR, BusType), sizeof(bus));
    switch (bus) {
    case BusTypeAta:
    case BusTypeSata:
    case BusTypeSas:
    case BusTypeNvme:
        break;
    default:
        return std::nullopt;
    }

    query.PropertyId = StorageDeviceSeekPenaltyProperty;
    DEVICE_SEEK_PENALTY_DESCRIPTOR descriptor{};
    if (!DeviceIoControl(disk, IOCTL_STORAGE_QUERY_PROPERTY, &query, sizeof(query),
        &descriptor, sizeof(descriptor), &returned, nullptr)
        || returned < sizeof(descriptor) || descriptor.Size < sizeof(descriptor)
        || descriptor.Version < sizeof(descriptor)) {
        return std::nullopt;
    }
    return descriptor.IncursSeekPenalty ? DiskType::HDD : DiskType::SSD;
}

void readDiskProperties(DiskInfo& info, const std::wstring& path) {
    const HANDLE disk = CreateFileW(path.c_str(), 0, FILE_SHARE_READ | FILE_SHARE_WRITE,
        nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (disk == INVALID_HANDLE_VALUE) {
        return;
    }
    const std::unique_ptr<void, decltype(&CloseHandle)> disk_handle(disk, CloseHandle);

    DISK_GEOMETRY_EX geometry{};
    DWORD returned = 0;
    if (DeviceIoControl(disk, IOCTL_DISK_GET_DRIVE_GEOMETRY_EX, nullptr, 0,
        &geometry, sizeof(geometry), &returned, nullptr)
        && returned >= offsetof(DISK_GEOMETRY_EX, Data) && geometry.DiskSize.QuadPart >= 0) {
        info.total_capacity = static_cast<std::uint64_t>(geometry.DiskSize.QuadPart);
    }
    info.disk_type = readDiskType(disk);
}

std::optional<std::string> formatAddress(const SOCKET_ADDRESS& address) {
    const SOCKADDR* socket_address = address.lpSockaddr;
    if (!socket_address || address.iSockaddrLength < static_cast<int>(sizeof(ADDRESS_FAMILY))) {
        return std::nullopt;
    }

    std::array<char, INET6_ADDRSTRLEN> buffer{};
    if (socket_address->sa_family == AF_INET
        && address.iSockaddrLength >= static_cast<int>(sizeof(SOCKADDR_IN))) {
        const auto* ipv4 = reinterpret_cast<const SOCKADDR_IN*>(socket_address);
        if (InetNtopA(AF_INET, &ipv4->sin_addr, buffer.data(), buffer.size())) {
            return std::string(buffer.data());
        }
    } else if (socket_address->sa_family == AF_INET6
        && address.iSockaddrLength >= static_cast<int>(sizeof(SOCKADDR_IN6))) {
        const auto* ipv6 = reinterpret_cast<const SOCKADDR_IN6*>(socket_address);
        if (InetNtopA(AF_INET6, &ipv6->sin6_addr, buffer.data(), buffer.size())) {
            std::string result(buffer.data());
            if (ipv6->sin6_scope_id) {
                result += '%' + std::to_string(ipv6->sin6_scope_id);
            }
            return result;
        }
    }
    return std::nullopt;
}

std::optional<std::string> selectIpAddress(const IP_ADAPTER_UNICAST_ADDRESS* addresses, bool& complete) {
    std::optional<std::string> ipv4;
    std::optional<std::string> ipv6;
    for (auto* entry = addresses; entry; entry = entry->Next) {
        auto address = formatAddress(entry->Address);
        if (!address) {
            complete = false;
            continue;
        }
        auto& selected = entry->Address.lpSockaddr->sa_family == AF_INET ? ipv4 : ipv6;
        if (!selected || *address < *selected) {
            selected = std::move(address);
        }
    }
    return ipv4 ? ipv4 : ipv6;
}

template <typename Entry>
std::optional<std::vector<std::string>> collectAddresses(const Entry* first, bool& complete) {
    std::vector<std::string> addresses;
    for (auto* entry = first; entry; entry = entry->Next) {
        if (auto address = formatAddress(entry->Address)) {
            addresses.push_back(std::move(*address));
        } else {
            complete = false;
        }
    }
    if (first && addresses.empty()) {
        return std::nullopt;
    }
    return addresses;
}

std::optional<std::string> formatMacAddress(const IP_ADAPTER_ADDRESSES& adapter) {
    const auto length = adapter.PhysicalAddressLength;
    if (!length || length > sizeof(adapter.PhysicalAddress)) {
        return std::nullopt;
    }

    constexpr char hex[] = "0123456789ABCDEF";
    std::string address;
    for (ULONG i = 0; i < length; ++i) {
        if (i) {
            address += ':';
        }
        const BYTE byte = adapter.PhysicalAddress[i];
        address += hex[byte >> 4];
        address += hex[byte & 0x0F];
    }
    return address;
}

std::optional<std::string> networkInterfaceName(ULONG type) {
    switch (type) {
    case IF_TYPE_ETHERNET_CSMACD:
        return "Ethernet";
    case IF_TYPE_IEEE80211:
        return "Wi-Fi";
    case IF_TYPE_SOFTWARE_LOOPBACK:
        return "Loopback";
    case IF_TYPE_TUNNEL:
        return "Tunnel";
    case IF_TYPE_PPP:
        return "PPP";
    case IF_TYPE_WWANPP:
    case IF_TYPE_WWANPP2:
        return "Cellular";
    default:
        return std::nullopt;
    }
}

std::optional<std::uint64_t> dedicatedGpuMemory(LUID luid) {
    D3DKMT_OPENADAPTERFROMLUID adapter{};
    adapter.AdapterLuid = luid;
    if (D3DKMTOpenAdapterFromLuid(&adapter) < 0) {
        return std::nullopt;
    }

    D3DKMT_SEGMENTSIZEINFO segments{};
    D3DKMT_QUERYADAPTERINFO query{};
    query.hAdapter = adapter.hAdapter;
    query.Type = KMTQAITYPE_GETSEGMENTSIZE;
    query.pPrivateDriverData = &segments;
    query.PrivateDriverDataSize = sizeof(segments);
    const auto result = D3DKMTQueryAdapterInfo(&query);

    D3DKMT_CLOSEADAPTER close{};
    close.hAdapter = adapter.hAdapter;
    const auto close_result = D3DKMTCloseAdapter(&close);
    if (result < 0 || close_result < 0) {
        return std::nullopt;
    }
    return segments.DedicatedVideoMemorySize;
}

void collectGpuMemory(std::vector<GpuInfo>& gpus) {
    ComPtr<IDXGIFactory1> factory;
    if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(factory.GetAddressOf())))) {
        return;
    }

    for (UINT index = 0;; ++index) {
        ComPtr<IDXGIAdapter1> adapter;
        const HRESULT result = factory->EnumAdapters1(index, adapter.GetAddressOf());
        if (FAILED(result)) {
            return;
        }

        DXGI_ADAPTER_DESC1 description{};
        if (FAILED(adapter->GetDesc1(&description)) || (description.Flags & DXGI_ADAPTER_FLAG_SOFTWARE)) {
            continue;
        }

        const auto id = gpuInstanceId(description.AdapterLuid);
        if (!id) {
            continue;
        }

        const auto gpu = std::find_if(gpus.begin(), gpus.end(), [&id](const GpuInfo& info) {
            return info.gpu_id == *id;
        });
        if (gpu != gpus.end()) {
            gpu->memory_total = dedicatedGpuMemory(description.AdapterLuid);
        }
    }
}

} // namespace

std::optional<std::string> deviceInstanceId(std::wstring_view instance_id) {
    auto result = toUtf8(instance_id);
    if (result) {
        for (char& character : *result) {
            if (character >= 'a' && character <= 'z') {
                character = static_cast<char>(character - 'a' + 'A');
            }
        }
    }
    return result;
}

std::optional<std::string> gpuInstanceId(LUID luid) {
    DISPLAYCONFIG_ADAPTER_NAME name{};
    name.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_ADAPTER_NAME;
    name.header.size = sizeof(name);
    name.header.adapterId = luid;
    if (DisplayConfigGetDeviceInfo(&name.header) != ERROR_SUCCESS) {
        return std::nullopt;
    }

    const HDEVINFO devices = SetupDiCreateDeviceInfoList(nullptr, nullptr);
    if (devices == INVALID_HANDLE_VALUE) {
        return std::nullopt;
    }
    const std::unique_ptr<void, decltype(&SetupDiDestroyDeviceInfoList)> device_set(
        devices, SetupDiDestroyDeviceInfoList);

    SP_DEVICE_INTERFACE_DATA interface_data{};
    interface_data.cbSize = sizeof(interface_data);
    if (!SetupDiOpenDeviceInterfaceW(devices, name.adapterDevicePath, 0, &interface_data)) {
        return std::nullopt;
    }

    SP_DEVINFO_DATA device{};
    device.cbSize = sizeof(device);
    DWORD required = 0;
    // The sizing call also fills the device info for the interface.
    if (SetupDiGetDeviceInterfaceDetailW(devices, &interface_data, nullptr, 0, &required, &device)
        || GetLastError() != ERROR_INSUFFICIENT_BUFFER) {
        return std::nullopt;
    }

    std::array<wchar_t, MAX_DEVICE_ID_LEN> id{};
    if (!SetupDiGetDeviceInstanceIdW(devices, &device, id.data(),
        static_cast<DWORD>(id.size()), nullptr)) {
        return std::nullopt;
    }
    return deviceInstanceId(id.data());
}

WinMetadataCollector::WinMetadataCollector() = default;

WinMetadataCollector::Snapshot WinMetadataCollector::collectSnapshot() {
    Snapshot snapshot{};
    auto& metadata = snapshot.metadata;
    metadata.os_type = detectOS();
    metadata.cpu_model = collectCpuModel();
    metadata.logical_processor_count = collectLogicalProcessorCount();
    metadata.total_memory = collectMemory();
    metadata.os_version = collectOSVersion();
    metadata.disks = collectDisks(snapshot.disks_complete);
    metadata.network_interfaces = collectNetwork(snapshot.network_complete, snapshot.adapters_without_ip);
    metadata.gpus = collectGpu(snapshot.gpus_complete);
    return snapshot;
}

std::optional<std::string> WinMetadataCollector::collectCpuModel() {
#if defined(_M_X64) || defined(_M_IX86)
    if (auto model = collectCpuModelCpuid()) {
        return model;
    }
#endif
    return collectCpuModelWmi();
}

#if defined(_M_X64) || defined(_M_IX86)
std::optional<std::string> WinMetadataCollector::collectCpuModelCpuid() {
    std::array<int, 4> cpu_info{};
    std::array<char, 49> brand{};

    __cpuid(cpu_info.data(), 0x80000000);
    const auto max_extended_id = static_cast<unsigned int>(cpu_info[0]);
    if (max_extended_id < 0x80000004) {
        return std::nullopt;
    }

    for (int block = 0; block < 3; ++block) {
        __cpuid(cpu_info.data(), 0x80000002 + block);
        std::memcpy(brand.data() + block * sizeof(cpu_info), cpu_info.data(), sizeof(cpu_info));
    }

    const std::string_view model(brand.data());
    const auto first = model.find_first_not_of(' ');
    if (first == std::string_view::npos) {
        return std::nullopt;
    }
    return std::string(model.substr(first, model.find_last_not_of(' ') - first + 1));
}
#endif

std::optional<std::string> WinMetadataCollector::collectCpuModelWmi() {
    WmiQuery query(L"SELECT Name FROM Win32_Processor");
    while (auto processor = query.next()) {
        if (auto model = readWmiText(*processor.Get(), L"Name")) {
            return model;
        }
    }
    return std::nullopt;
}

std::optional<std::uint32_t> WinMetadataCollector::collectLogicalProcessorCount() {
    const DWORD count = GetActiveProcessorCount(ALL_PROCESSOR_GROUPS);
    if (!count) {
        return std::nullopt;
    }
    return static_cast<std::uint32_t>(count);
}

std::optional<std::uint64_t> WinMetadataCollector::collectMemory() {
    MEMORYSTATUSEX memory_status{};
    memory_status.dwLength = sizeof(memory_status);

    if (!GlobalMemoryStatusEx(&memory_status)) {
        return std::nullopt;
    }
    return memory_status.ullTotalPhys;
}

std::optional<std::vector<DiskInfo>> WinMetadataCollector::collectDisks() {
    bool complete = false;
    return collectDisks(complete);
}

std::optional<std::vector<DiskInfo>> WinMetadataCollector::collectDisks(bool& complete) {
    WmiQuery query(L"SELECT PNPDeviceID, DeviceID, Model FROM Win32_DiskDrive");
    std::vector<DiskInfo> disks;
    bool missing_id = false;
    while (auto row = query.next()) {
        const auto instance_id = readWmiString(*row.Get(), L"PNPDeviceID");
        auto id = instance_id ? deviceInstanceId(*instance_id) : std::nullopt;
        if (!id) {
            missing_id = true;
            continue;
        }

        DiskInfo disk{};
        disk.disk_id = std::move(*id);
        disk.disk_model = readWmiText(*row.Get(), L"Model");
        if (const auto path = readWmiString(*row.Get(), L"DeviceID")) {
            readDiskProperties(disk, *path);
        }
        disks.push_back(std::move(disk));
    }
    complete = query.completed() && !missing_id;
    if (disks.empty() && !complete) {
        return std::nullopt;
    }
    return disks;
}

std::optional<std::vector<NetworkAdapter>> WinMetadataCollector::collectNetwork() {
    bool complete = false;
    std::unordered_set<std::string> adapters_without_ip;
    return collectNetwork(complete, adapters_without_ip);
}

std::optional<std::vector<NetworkAdapter>> WinMetadataCollector::collectNetwork(
    bool& complete, std::unordered_set<std::string>& adapters_without_ip) {
    ULONG buffer_size = 15 * 1024;
    std::vector<IP_ADAPTER_ADDRESSES> buffer;
    ULONG result = ERROR_BUFFER_OVERFLOW;
    constexpr int max_attempts = 3;
    for (int attempt = 0; attempt < max_attempts && result == ERROR_BUFFER_OVERFLOW; ++attempt) {
        if (!buffer_size) {
            return std::nullopt;
        }
        buffer.resize((static_cast<std::size_t>(buffer_size) - 1) / sizeof(IP_ADAPTER_ADDRESSES) + 1);
        result = GetAdaptersAddresses(AF_UNSPEC, GAA_FLAG_INCLUDE_ALL_INTERFACES
            | GAA_FLAG_INCLUDE_GATEWAYS | GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST,
            nullptr, buffer.data(), &buffer_size);
    }

    if (result == ERROR_NO_DATA) {
        complete = true;
        return std::vector<NetworkAdapter>{};
    }
    if (result != ERROR_SUCCESS) {
        return std::nullopt;
    }

    std::vector<NetworkAdapter> adapters;
    complete = true;
    for (auto* entry = buffer.data(); entry; entry = entry->Next) {
        if (!entry->AdapterName || !*entry->AdapterName) {
            complete = false;
            continue;
        }
        NetworkAdapter adapter{};
        adapter.interface_id = entry->AdapterName;
        adapter.ip_address = selectIpAddress(entry->FirstUnicastAddress, complete);
        if (!entry->FirstUnicastAddress) {
            adapters_without_ip.insert(adapter.interface_id);
        }
        adapter.mac_address = formatMacAddress(*entry);
        adapter.network_interface_name = networkInterfaceName(entry->IfType);
        if (entry->TransmitLinkSpeed == entry->ReceiveLinkSpeed
            && entry->ReceiveLinkSpeed != (std::numeric_limits<ULONG64>::max)()) {
            adapter.link_speed = entry->ReceiveLinkSpeed;
        }
        adapter.gateways = collectAddresses(entry->FirstGatewayAddress, complete);
        adapter.dns_servers = collectAddresses(entry->FirstDnsServerAddress, complete);
        adapters.push_back(std::move(adapter));
    }
    if (adapters.empty()) {
        return std::nullopt;
    }
    return adapters;
}

std::optional<std::string> WinMetadataCollector::collectOSVersion() {
    WmiQuery query(L"SELECT Caption, Version FROM Win32_OperatingSystem");
    const auto os = query.next();
    if (!os) {
        return std::nullopt;
    }

    auto caption = readWmiText(*os.Get(), L"Caption");
    const auto version = readWmiText(*os.Get(), L"Version");
    if (!caption) {
        return version;
    }
    if (version) {
        *caption += ' ' + *version;
    }
    return caption;
}

std::optional<std::vector<GpuInfo>> WinMetadataCollector::collectGpu() {
    bool complete = false;
    return collectGpu(complete);
}

std::optional<std::vector<GpuInfo>> WinMetadataCollector::collectGpu(bool& complete) {
    WmiQuery query(L"SELECT PNPDeviceID, Name, DriverVersion FROM Win32_VideoController");
    std::vector<GpuInfo> gpus;
    bool missing_id = false;
    while (auto row = query.next()) {
        const auto instance_id = readWmiString(*row.Get(), L"PNPDeviceID");
        auto id = instance_id ? deviceInstanceId(*instance_id) : std::nullopt;
        if (!id) {
            missing_id = true;
            continue;
        }

        GpuInfo gpu{};
        gpu.gpu_id = std::move(*id);
        gpu.gpu_model = readWmiText(*row.Get(), L"Name");
        gpu.driver_version = readWmiText(*row.Get(), L"DriverVersion");
        gpus.push_back(std::move(gpu));
    }
    complete = query.completed() && !missing_id;
    if (gpus.empty() && !complete) {
        return std::nullopt;
    }
    if (!gpus.empty()) {
        collectGpuMemory(gpus);
    }
    return gpus;
}