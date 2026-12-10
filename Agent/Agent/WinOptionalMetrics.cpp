#include "Collector/Win/WinOptionalMetrics.h"
#include "Collector/Win/WinDeviceId.h"

#include <d3dkmthk.h>
#include <dxgi.h>
#include <netlistmgr.h>
#include <pdh.h>
#include <pdhmsg.h>
#include <wrl/client.h>

#include <algorithm>
#include <cmath>
#include <limits>
#include <map>
#include <memory>
#include <string_view>
#include <tuple>
#include <utility>

#pragma comment(lib, "dxgi.lib")
#pragma comment(lib, "gdi32.lib")
#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "pdh.lib")

using Microsoft::WRL::ComPtr;

namespace {

constexpr auto period = std::chrono::seconds(1);

struct GpuInstance {
    std::uint64_t luid;
    std::uint32_t physical;
    std::uint32_t engine;
};

std::optional<std::uint32_t> parseNumber(std::wstring_view token, unsigned base) {
    if (token.empty()) {
        return std::nullopt;
    }
    std::uint32_t number = 0;
    for (const wchar_t ch : token) {
        unsigned digit;
        if (ch >= L'0' && ch <= L'9') {
            digit = ch - L'0';
        } else if (ch >= L'a' && ch <= L'f') {
            digit = ch - L'a' + 10;
        } else if (ch >= L'A' && ch <= L'F') {
            digit = ch - L'A' + 10;
        } else {
            return std::nullopt;
        }
        if (digit >= base || number > ((std::numeric_limits<std::uint32_t>::max)() - digit) / base) {
            return std::nullopt;
        }
        number = number * base + digit;
    }
    return number;
}

std::optional<std::uint32_t> readNumber(
    std::wstring_view& name, std::wstring_view prefix, unsigned base) {
    if (!name.starts_with(prefix)) {
        return std::nullopt;
    }
    name.remove_prefix(prefix.size());
    const auto separator = name.find(L'_');
    const auto number = parseNumber(name.substr(0, separator), base);
    name.remove_prefix(separator == name.npos ? name.size() : separator);
    return number;
}

std::optional<GpuInstance> parseGpuInstance(std::wstring_view name, bool engine_counter) {
    // GPU Engine adds a process prefix and identifies the engine in the physical adapter.
    if (engine_counter && !readNumber(name, L"pid_", 10)) {
        return std::nullopt;
    }
    const auto high = readNumber(name, engine_counter ? L"_luid_0x" : L"luid_0x", 16);
    const auto low = readNumber(name, L"_0x", 16);
    const auto physical = readNumber(name, L"_phys_", 10);
    if (!high || !low || !physical) {
        return std::nullopt;
    }

    GpuInstance instance{(static_cast<std::uint64_t>(*high) << 32) | *low, *physical, 0};
    if (engine_counter) {
        const auto engine = readNumber(name, L"_eng_", 10);
        if (!engine || !name.starts_with(L"_engtype_")) {
            return std::nullopt;
        }
        instance.engine = *engine;
    } else if (!name.empty()) {
        return std::nullopt;
    }
    return instance;
}

template<typename Read>
void readCounters(PDH_HCOUNTER counter, DWORD format, Read read) {
    if (!counter) {
        return;
    }
    for (int attempt = 0; attempt < 3; ++attempt) {
        DWORD size = 0;
        DWORD count = 0;
        if (PdhGetFormattedCounterArrayW(counter, format, &size, &count, nullptr) != PDH_MORE_DATA || !size) {
            return;
        }

        std::vector<PDH_FMT_COUNTERVALUE_ITEM_W> buffer((size - 1) / sizeof(buffer.front()) + 1);
        const auto status = PdhGetFormattedCounterArrayW(counter, format, &size, &count, buffer.data());
        if (status == PDH_MORE_DATA) {
            continue;
        }
        if (status != ERROR_SUCCESS || count > buffer.size()) {
            return;
        }

        for (DWORD index = 0; index < count; ++index) {
            const auto& item = buffer[index];
            if (item.szName && (item.FmtValue.CStatus == PDH_CSTATUS_VALID_DATA
                || item.FmtValue.CStatus == PDH_CSTATUS_NEW_DATA)) {
                read(item.szName, item.FmtValue);
            }
        }
        return;
    }
}

using PhysicalGpu = std::pair<std::uint64_t, std::uint32_t>;

std::map<PhysicalGpu, float> gpuUsage(PDH_HCOUNTER counter) {
    std::map<std::tuple<std::uint64_t, std::uint32_t, std::uint32_t>, double> engines;
    readCounters(counter, PDH_FMT_DOUBLE | PDH_FMT_NOCAP100,
        [&](std::wstring_view name, const PDH_FMT_COUNTERVALUE& value) {
            const auto instance = parseGpuInstance(name, true);
            if (instance && std::isfinite(value.doubleValue) && value.doubleValue >= 0) {
                engines[{instance->luid, instance->physical, instance->engine}] += value.doubleValue;
            }
        });

    std::map<PhysicalGpu, float> busiest;
    for (const auto& [key, usage] : engines) {
        const auto& [luid, physical, engine] = key;
        auto& representative = busiest[{luid, physical}];
        representative = (std::max)(representative, static_cast<float>((std::min)(usage, 100.0)));
    }
    return busiest;
}

std::map<PhysicalGpu, std::optional<std::uint64_t>> gpuDedicatedUsage(PDH_HCOUNTER counter) {
    std::map<PhysicalGpu, std::optional<std::uint64_t>> memory;
    readCounters(counter, PDH_FMT_LARGE | PDH_FMT_NOSCALE | PDH_FMT_NOCAP100,
        [&](std::wstring_view name, const PDH_FMT_COUNTERVALUE& value) {
            const auto instance = parseGpuInstance(name, false);
            if (instance && value.largeValue >= 0) {
                const auto [entry, inserted] = memory.emplace(
                    PhysicalGpu{instance->luid, instance->physical}, static_cast<std::uint64_t>(value.largeValue));
                if (!inserted) {
                    entry->second.reset();
                }
            }
        });
    return memory;
}

template<typename Data>
bool readAdapterInfo(D3DKMT_HANDLE handle, KMTQUERYADAPTERINFOTYPE type, Data& data) {
    D3DKMT_QUERYADAPTERINFO query{handle, type, &data, sizeof(data)};
    return D3DKMTQueryAdapterInfo(&query) >= 0;
}

bool readPhysicalAdapter(LUID luid, std::optional<float>& temperature) {
    D3DKMT_OPENADAPTERFROMLUID adapter{};
    adapter.AdapterLuid = luid;
    if (D3DKMTOpenAdapterFromLuid(&adapter) < 0) {
        return false;
    }

    D3DKMT_PHYSICAL_ADAPTER_COUNT count{};
    const bool single = readAdapterInfo(adapter.hAdapter, KMTQAITYPE_PHYSICALADAPTERCOUNT, count)
        && count.Count == 1;
    if (single) {
        D3DKMT_ADAPTER_PERFDATA data{};
        if (readAdapterInfo(adapter.hAdapter, KMTQAITYPE_ADAPTERPERFDATA, data)) {
            if (data.Temperature > 0) {
                temperature = static_cast<float>(data.Temperature) / 10.0f;
            } else if (data.PowerStateOverride != 0) {
                D3DKMT_ADAPTER_PERFDATACAPS caps{};
                if (readAdapterInfo(adapter.hAdapter, KMTQAITYPE_ADAPTERPERFDATA_CAPS, caps)
                    && caps.TemperatureMax > 0) {
                    temperature = 0.0f;
                }
            }
        }
    }

    D3DKMT_CLOSEADAPTER close{};
    close.hAdapter = adapter.hAdapter;
    return D3DKMTCloseAdapter(&close) >= 0 && single;
}

std::optional<std::vector<GpuMetric>> collectGpus(PDH_HCOUNTER engine_counter, PDH_HCOUNTER memory_counter) {
    ComPtr<IDXGIFactory1> factory;
    if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(factory.GetAddressOf())))) {
        return std::nullopt;
    }

    const auto usage = gpuUsage(engine_counter);
    const auto memory = gpuDedicatedUsage(memory_counter);
    std::vector<GpuMetric> gpus;
    bool incomplete = false;

    for (UINT index = 0;; ++index) {
        ComPtr<IDXGIAdapter1> adapter;
        const HRESULT status = factory->EnumAdapters1(index, adapter.GetAddressOf());
        if (status == DXGI_ERROR_NOT_FOUND) {
            break;
        }
        if (FAILED(status)) {
            incomplete = true;
            break;
        }
        DXGI_ADAPTER_DESC1 description{};
        if (FAILED(adapter->GetDesc1(&description))) {
            incomplete = true;
            continue;
        }
        if (description.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) {
            continue;
        }

        auto id = gpuInstanceId(description.AdapterLuid);
        if (!id) {
            incomplete = true;
            continue;
        }

        GpuMetric gpu{};
        gpu.gpu_id = std::move(*id);
        // One LUID can represent several linked devices. The existing PnP lookup yields one ID.
        if (readPhysicalAdapter(description.AdapterLuid, gpu.temperature)) {
            const auto& luid = description.AdapterLuid;
            const PhysicalGpu key{
                (static_cast<std::uint64_t>(static_cast<std::uint32_t>(luid.HighPart)) << 32) | luid.LowPart, 0};
            if (const auto value = usage.find(key); value != usage.end()) {
                gpu.gpu_usage = value->second;
            }
            if (const auto value = memory.find(key); value != memory.end()) {
                gpu.memory_used = value->second;
            }
        } else {
            gpu.temperature.reset();
        }
        gpus.push_back(std::move(gpu));
    }

    if (gpus.empty() && incomplete) {
        return std::nullopt;
    }
    return gpus;
}

std::optional<bool> collectConnectivity(ComPtr<INetworkListManager>& manager) {
    if (!manager && FAILED(CoCreateInstance(__uuidof(NetworkListManager), nullptr, CLSCTX_ALL,
        IID_PPV_ARGS(manager.GetAddressOf())))) {
        return std::nullopt;
    }

    NLM_CONNECTIVITY connectivity{};
    if (FAILED(manager->GetConnectivity(&connectivity))) {
        manager.Reset();
        return std::nullopt;
    }
    return (connectivity & (NLM_CONNECTIVITY_IPV4_INTERNET | NLM_CONNECTIVITY_IPV6_INTERNET)) != 0;
}

} // namespace

WinOptionalMetrics::WinOptionalMetrics()
    : worker([this](std::stop_token stop) { collect(stop); }) {
}

void WinOptionalMetrics::apply(Metric& metric) {
    const std::lock_guard lock(mutex);
    if (Clock::now() - sampled_at <= period * 2) {
        metric.gpus = gpus;
        metric.network.connection_status = internet_connected;
    }
}

void WinOptionalMetrics::collect(std::stop_token stop) {
    const HRESULT apartment = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    ComPtr<INetworkListManager> manager;

    PDH_HQUERY query = nullptr;
    PDH_HCOUNTER engine_counter = nullptr;
    PDH_HCOUNTER memory_counter = nullptr;
    if (PdhOpenQueryW(nullptr, 0, &query) == ERROR_SUCCESS) {
        if (PdhAddEnglishCounterW(query, L"\\GPU Engine(*)\\Utilization Percentage",
            0, &engine_counter) != ERROR_SUCCESS) {
            engine_counter = nullptr;
        }
        if (PdhAddEnglishCounterW(query, L"\\GPU Adapter Memory(*)\\Dedicated Usage",
            0, &memory_counter) != ERROR_SUCCESS) {
            memory_counter = nullptr;
        }
    } else {
        query = nullptr;
    }
    const std::unique_ptr<void, decltype(&PdhCloseQuery)> query_handle(query, PdhCloseQuery);

    auto deadline = Clock::now();
    bool previous_counters = false;
    while (!stop.stop_requested()) {
        const auto sample_time = Clock::now();
        const bool counters = query && PdhCollectQueryData(query) == ERROR_SUCCESS;
        auto next_gpus = collectGpus(counters && previous_counters ? engine_counter : nullptr,
            counters ? memory_counter : nullptr);
        previous_counters = counters;
        const auto next_connectivity = SUCCEEDED(apartment) ? collectConnectivity(manager) : std::nullopt;

        std::unique_lock lock(mutex);
        sampled_at = sample_time;
        gpus = std::move(next_gpus);
        internet_connected = next_connectivity;

        deadline += period;
        const auto now = Clock::now();
        if (deadline < now) {
            deadline += ((now - deadline) / period + 1) * period;
        }
        wake.wait_until(lock, stop, deadline, [] { return false; });
    }

    manager.Reset();
    if (SUCCEEDED(apartment)) {
        CoUninitialize();
    }
}
