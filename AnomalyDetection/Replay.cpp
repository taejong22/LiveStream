#include "Detector.h"
#include "../Agent/Common/PayloadSerialization.h"

#include <Windows.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <iterator>
#include <locale>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string_view>
#include <thread>
#include <utility>

namespace {

constexpr std::uint64_t demo_start_ms = 1'800'000'000'000;
constexpr std::uint64_t bytes_per_mib = 1024ull * 1024;

class ConsoleEncoding {
public:
    ConsoleEncoding() {
        if (previous_ != 0 && previous_ != CP_UTF8) {
            SetConsoleOutputCP(CP_UTF8);
        }
    }

    ~ConsoleEncoding() {
        std::cout.flush();
        std::cerr.flush();
        if (previous_ != 0 && previous_ != CP_UTF8) {
            SetConsoleOutputCP(previous_);
        }
    }

private:
    const UINT previous_ = GetConsoleOutputCP();
};

std::string toUtf8(std::wstring_view value) {
    if (value.empty()) {
        return {};
    }
    const int length = static_cast<int>(value.size());
    const int size = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, value.data(), length,
                                        nullptr, 0, nullptr, nullptr);
    if (size == 0) {
        throw std::runtime_error("UTF-16 텍스트를 읽을 수 없습니다.");
    }
    std::string result(size, '\0');
    WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, value.data(), length,
                        result.data(), size, nullptr, nullptr);
    return result;
}

std::string readLog(const std::filesystem::path& path) {
    std::ifstream file(path, std::ios::binary);
    if (!file) {
        throw std::runtime_error("로그 파일을 열 수 없습니다. " + toUtf8(path.native()));
    }
    std::string text(std::istreambuf_iterator<char>{file}, {});
    if (text.starts_with("\xef\xbb\xbf")) {
        text.erase(0, 3);
    } else if (text.starts_with("\xff\xfe") || text.starts_with("\xfe\xff")) {
        if (text.size() % 2 != 0) {
            throw std::runtime_error("UTF-16 로그 파일의 끝이 잘렸습니다. " + toUtf8(path.native()));
        }
        const bool little_endian = text.starts_with("\xff\xfe");
        std::wstring wide;
        wide.reserve((text.size() - 2) / 2);
        for (std::size_t index = 2; index < text.size(); index += 2) {
            const auto low = static_cast<unsigned char>(text[index + !little_endian]);
            const auto high = static_cast<unsigned char>(text[index + little_endian]);
            wide.push_back(static_cast<wchar_t>(low | (high << 8)));
        }
        text = toUtf8(wide);
    }
    return text;
}

std::optional<Metric> parseMetricRecord(std::string_view line) {
    // Agent --standalone writes metadata and metric records with these envelopes.
    constexpr std::string_view metric_prefix = R"({"type":"metric","payload":)";
    constexpr std::string_view metadata_prefix = R"({"type":"metadata",)";
    constexpr std::string_view whitespace = " \t\r\n";
    const auto first = line.find_first_not_of(whitespace);
    if (first == std::string_view::npos) {
        return std::nullopt;
    }
    const auto record = line.substr(first, line.find_last_not_of(whitespace) - first + 1);
    if (record.starts_with(metadata_prefix) && record.ends_with('}')) {
        return std::nullopt;
    }
    if (record.starts_with(metric_prefix) && record.ends_with('}')) {
        const auto payload = record.substr(metric_prefix.size(), record.size() - metric_prefix.size() - 1);
        auto metric = PayloadSerialization::deserializeMetric(payload);
        if (metric && metric->timestamp) {
            return metric;
        }
    }
    throw std::invalid_argument("측정 시각이 포함된 Agent 로그를 읽을 수 없습니다.");
}

void appendLog(std::vector<Sample>& samples, const std::string& pc_id, const std::filesystem::path& path) {
    std::istringstream stream(readLog(path));
    std::string line;
    for (std::size_t number = 1; std::getline(stream, line); ++number) {
        try {
            if (auto metric = parseMetricRecord(line)) {
                samples.push_back({pc_id, std::move(*metric)});
            }
        } catch (const std::invalid_argument& error) {
            throw std::runtime_error(toUtf8(path.native()) + ":" + std::to_string(number) + "행: " + error.what());
        }
    }
}

std::vector<Sample> demoSamples() {
    std::vector<Sample> samples;
    for (std::uint64_t second = 0; second < 39; ++second) {
        for (int pc = 1; pc <= 4; ++pc) {
            Metric data;
            data.timestamp = demo_start_ms + second * 1000;
            data.cpu.cpu_usage = 30.f;
            if ((second == 2 || second == 3) && pc == 1) {
                data.cpu.cpu_usage = 97.f;
            }
            if (second >= 7 && second <= 13) {
                data.cpu.cpu_usage = pc == 1 ? 96.f : 75.f;
            }
            if (second >= 26 && second <= 34 && pc == 4) {
                data.cpu.cpu_usage = second == 29 ? std::nullopt : std::optional{75.f};
            }
            const float disk = second >= 17 && second <= 23 && pc == 2 ? 97.f : 65.f;
            data.disk.volumes = std::vector{VolumeMetric{"C:", disk}};
            samples.push_back({"PC-0" + std::to_string(pc), std::move(data)});
        }
    }
    return samples;
}

std::vector<Sample> historyDemoSamples() {
    std::vector<Sample> samples;
    for (std::uint64_t second = 0; second < 75; ++second) {
        Metric data;
        data.timestamp = demo_start_ms + second * 1000;
        const bool brief_spike = second == 62 || second == 63;
        const bool sustained_load = second >= 66 && second <= 71;
        data.cpu.cpu_usage = brief_spike || sustained_load ? 55.f : 20.f;
        samples.push_back({"PC-01", std::move(data)});
    }
    return samples;
}

std::vector<Sample> memoryDemoSamples() {
    std::vector<Sample> samples;
    for (std::uint64_t second = 0; second < 32; ++second) {
        Metric data;
        data.timestamp = demo_start_ms + second * 1000;
        auto& memory = data.memory;
        memory.memory_usage = 70.f;
        memory.memory_available = 4096 * bytes_per_mib;
        if (second < 6) {
            memory.memory_usage = 94.f;
            memory.memory_available = 2048 * bytes_per_mib;
        } else if (second < 12) {
            memory.memory_usage = 82.f;
            memory.memory_available = 768 * bytes_per_mib;
        } else if (second < 14 || (second >= 16 && second <= 27)) {
            memory.memory_usage = 94.f;
            memory.memory_available = 768 * bytes_per_mib;
            if (second == 20) {
                memory.memory_available.reset();
            }
        } else if (second >= 28 && second <= 30) {
            memory.memory_usage = 88.f;
            memory.memory_available = 1536 * bytes_per_mib;
        }
        samples.push_back({"PC-01", std::move(data)});
    }
    return samples;
}

std::vector<Sample> combinedDemoSamples() {
    std::vector<Sample> samples;
    for (std::uint64_t second = 0; second < 43; ++second) {
        const bool cpu_high = (second >= 2 && second <= 8) || (second >= 26 && second <= 34);
        const bool memory_low = (second >= 14 && second <= 20) || (second >= 26 && second <= 39);
        Metric data;
        data.timestamp = demo_start_ms + second * 1000;
        data.cpu.cpu_usage = cpu_high ? 96.f : 30.f;
        data.memory.memory_usage = memory_low ? 94.f : 70.f;
        data.memory.memory_available = (memory_low ? 768 : 4096) * bytes_per_mib;
        samples.push_back({"PC-01", std::move(data)});
    }
    return samples;
}

std::vector<Sample> diskIoDemoSamples() {
    std::vector<Sample> samples;
    for (std::uint64_t second = 0; second < 84; ++second) {
        const bool read_spike = second == 60 || second == 61 || (second >= 65 && second <= 71);
        const bool write_spike = second >= 75 && second <= 80;
        Metric metric;
        metric.timestamp = demo_start_ms + second * 1000;
        metric.disk.physical_disks = std::vector{
            DiskIo{"DISK-01", (read_spike ? 55 : 5) * bytes_per_mib, 3 * bytes_per_mib},
            DiskIo{"DISK-02", 5 * bytes_per_mib, (write_spike ? 45 : 3) * bytes_per_mib},
        };
        samples.push_back({"PC-01", std::move(metric)});
    }
    return samples;
}

std::vector<Sample> gpuDemoSamples() {
    std::vector<Sample> samples;
    for (std::uint64_t second = 0; second < 30; ++second) {
        const bool high_usage = second == 2 || second == 3 || (second >= 7 && second <= 13);
        const bool hot = second >= 16 && second <= 26;
        const float temperature = second == 19 ? 0.f : hot ? 90.f : 70.f;
        Metric metric;
        metric.timestamp = demo_start_ms + second * 1000;
        metric.gpus = std::vector{
            GpuMetric{"GPU-01", high_usage ? 97.f : 40.f, std::nullopt, 70.f},
            GpuMetric{"GPU-02", std::nullopt, std::nullopt, temperature},
        };
        samples.push_back({"PC-01", std::move(metric)});
    }
    return samples;
}

std::vector<Sample> networkDemoSamples() {
    std::vector<Sample> samples;
    for (std::uint64_t second = 0; second < 87; ++second) {
        const bool download_spike = second == 60 || second == 61 || (second >= 65 && second <= 71);
        const bool upload_drop = second >= 76 && second <= 83;
        Metric metric;
        metric.timestamp = demo_start_ms + second * 1000;
        metric.network.upload_rate = (upload_drop ? 0 : 4) * bytes_per_mib;
        metric.network.download_rate = (download_spike ? 20 : 8) * bytes_per_mib;
        samples.push_back({"PC-01", std::move(metric)});
    }
    return samples;
}

enum DemoMetric : unsigned {
    demo_cpu = 1 << 0,
    demo_memory = 1 << 1,
    demo_volume = 1 << 2,
    demo_disk_io = 1 << 3,
    demo_gpu = 1 << 4,
    demo_network = 1 << 5,
};

struct DemoScenario {
    std::wstring_view argument;
    std::string_view title;
    std::vector<Sample> (*samples)();
    unsigned metrics;
};

constexpr std::array scenarios{
    DemoScenario{L"--demo", "모의 PC 4대 이상탐지 결과", demoSamples, demo_cpu | demo_volume},
    DemoScenario{L"--demo-history", "모의 PC 1대의 평소 대비 CPU 이상탐지", historyDemoSamples, demo_cpu},
    DemoScenario{L"--demo-memory", "모의 PC 1대의 메모리 부족 탐지", memoryDemoSamples, demo_memory},
    DemoScenario{L"--demo-combined", "모의 PC 1대의 CPU·메모리 복합 이상탐지", combinedDemoSamples,
                 demo_cpu | demo_memory},
    DemoScenario{L"--demo-disk-io", "디스크 읽기·쓰기 이상탐지", diskIoDemoSamples, demo_disk_io},
    DemoScenario{L"--demo-gpu", "GPU 사용률·온도 이상탐지", gpuDemoSamples, demo_gpu},
    DemoScenario{L"--demo-network", "네트워크 송수신량 이상탐지", networkDemoSamples, demo_network},
};

template<class Number>
void printDemoValue(std::optional<Number> value, std::string_view unit, double divisor = 1.0) {
    if (value) {
        std::cout << static_cast<double>(*value) / divisor << unit;
    } else {
        std::cout << "측정값 없음";
    }
}

void printTime(std::ostream& out, std::uint64_t timestamp_ms, bool demo);

void printSamples(std::uint64_t timestamp_ms, std::span<const Sample> samples, unsigned metrics, bool demo) {
    std::cout << '[';
    printTime(std::cout, timestamp_ms, demo);
    std::cout << (demo ? "] [모의 데이터]\n" : "] [실측 데이터]\n");
    const char* separator = demo ? " | " : "\n    ";
    for (const auto& sample : samples) {
        const auto& data = sample.metric;
        std::cout << "  " << sample.pc_id;
        if (metrics & demo_cpu) {
            std::cout << separator << "CPU ";
            printDemoValue(data.cpu.cpu_usage, "%");
        }
        if (metrics & demo_memory) {
            std::cout << separator << "메모리 ";
            printDemoValue(data.memory.memory_usage, "%");
            std::cout << ", 가용 ";
            printDemoValue(data.memory.memory_available, " MiB", bytes_per_mib);
        }
        if (metrics & demo_volume) {
            if (data.disk.volumes && !data.disk.volumes->empty()) {
                for (const auto& volume : *data.disk.volumes) {
                    std::cout << separator << volume.volume_id << " 사용률 ";
                    printDemoValue(volume.disk_usage, "%");
                }
            } else {
                std::cout << separator << "볼륨 측정값 없음";
            }
        }
        if (metrics & demo_disk_io) {
            if (data.disk.physical_disks && !data.disk.physical_disks->empty()) {
                for (const auto& disk : *data.disk.physical_disks) {
                    std::cout << separator << disk.disk_id << " 읽기 ";
                    printDemoValue(disk.disk_read_rate, " MiB/s", bytes_per_mib);
                    std::cout << ", 쓰기 ";
                    printDemoValue(disk.disk_write_rate, " MiB/s", bytes_per_mib);
                }
            } else {
                std::cout << separator << "디스크 I/O 측정값 없음";
            }
        }
        if (metrics & demo_gpu) {
            if (data.gpus && !data.gpus->empty()) {
                for (const auto& gpu : *data.gpus) {
                    std::cout << separator << gpu.gpu_id << " 사용률 ";
                    printDemoValue(gpu.gpu_usage, "%");
                    std::cout << ", 온도 ";
                    printDemoValue(gpu.temperature && *gpu.temperature > 0 ? gpu.temperature : std::nullopt, " °C");
                }
            } else {
                std::cout << separator << "GPU 측정값 없음";
            }
        }
        if (metrics & demo_network) {
            std::cout << separator << "송신 ";
            printDemoValue(data.network.upload_rate, " MiB/s", bytes_per_mib);
            std::cout << ", 수신 ";
            printDemoValue(data.network.download_rate, " MiB/s", bytes_per_mib);
        }
        std::cout << '\n';
    }
    std::cout.flush();
}

struct UnitLabel {
    const char* json;
    const char* console;
};

UnitLabel unitLabel(MeasurementUnit unit) {
    switch (unit) {
    case MeasurementUnit::celsius: return {"celsius", " °C"};
    case MeasurementUnit::mebibytes_per_second: return {"mebibytes_per_second", " MiB/s"};
    case MeasurementUnit::percentage_points: return {"percentage_points", "%p"};
    case MeasurementUnit::percent: return {"percent", "%"};
    }
    return {"", ""};
}

void writeJsonString(std::ostream& out, std::string_view value) {
    constexpr std::string_view hex = "0123456789abcdef";
    out << '"';
    for (unsigned char ch : value) {
        if (ch == '"' || ch == '\\') {
            out << '\\' << ch;
        } else if (ch < 0x20) {
            out << "\\u00" << hex[ch >> 4] << hex[ch & 0x0f];
        } else {
            out << ch;
        }
    }
    out << '"';
}

void printJson(const AnomalyEvent& event, const std::string& group_id, bool demo) {
    auto& out = std::cout;
    out << std::setprecision(9) << "{\"pc_id\":";
    writeJsonString(out, event.pc_id);
    out << ",\"group_id\":";
    writeJsonString(out, group_id);
    out << ",\"metric\":";
    writeJsonString(out, event.metric);
    out << ",\"resource\":";
    writeJsonString(out, event.resource);
    out << ",\"status\":\"" << (event.opened ? "opened" : "recovered") << '"'
        << ",\"timestamp_ms\":" << event.timestamp_ms << ",\"condition_since_ms\":" << event.condition_since_ms;
    if (const auto& measurement = event.measurement) {
        out << ",\"observed\":" << measurement->observed << ",\"threshold\":" << measurement->threshold
            << ",\"unit\":\"" << unitLabel(measurement->unit).json << '"';
        if (measurement->baseline) {
            out << ",\"baseline_median\":" << *measurement->baseline
                << ",\"comparison\":\"" << (measurement->at_least ? "at_least" : "at_most") << '"';
        }
    }
    if (const auto& baseline = event.cpu_baseline) {
        out << ",\"cpu_usage_pct\":" << baseline->cpu_usage;
        if (baseline->scope == BaselineScope::peers) {
            out << ",\"peer_median_pct\":" << baseline->median << ",\"peer_count\":" << baseline->count;
        } else {
            out << ",\"history_median_pct\":" << baseline->median
                << ",\"history_sample_count\":" << baseline->count;
        }
    }
    if (const auto& memory = event.memory) {
        out << ",\"available_memory_bytes\":" << memory->available_bytes
            << ",\"available_memory_threshold_bytes\":" << memory->threshold_bytes;
    }
    if (const auto& combined = event.combined) {
        out << ",\"cpu_overload_active\":" << (combined->cpu_overload_active ? "true" : "false")
            << ",\"memory_pressure_active\":" << (combined->memory_pressure_active ? "true" : "false");
        if (combined->cpu_usage) {
            out << ",\"cpu_usage_pct\":" << *combined->cpu_usage;
        }
        if (combined->memory_usage) {
            out << ",\"memory_usage_pct\":" << *combined->memory_usage;
        }
        if (combined->memory_available_bytes) {
            out << ",\"available_memory_bytes\":" << *combined->memory_available_bytes;
        }
    }
    if (demo) {
        out << ",\"demo_second\":" << (event.timestamp_ms - demo_start_ms) / 1000;
    }
    out << "}\n";
}

void printTime(std::ostream& out, std::uint64_t timestamp_ms, bool demo) {
    if (demo) {
        out << (timestamp_ms - demo_start_ms) / 1000 << "초";
        return;
    }
    const auto seconds = static_cast<std::time_t>(timestamp_ms / 1000);
    std::tm local{};
    if (localtime_s(&local, &seconds) == 0) {
        out << std::put_time(&local, "%Y-%m-%d %H:%M:%S");
    } else {
        out << timestamp_ms << "ms (유닉스 시각)";
    }
}

void printConsoleEvent(const AnomalyEvent& event, bool demo) {
    auto& out = std::cout;
    out << '[';
    printTime(out, event.timestamp_ms, demo);
    const char* status = event.combined
        ? (event.opened ? "복합 이상 감지" : "복합 이상 종료")
        : (event.opened ? "이상 감지" : "복구");
    out << "] [" << status << "] " << event.pc_id << " | ";

    if (const auto& combined = event.combined) {
        out << "CPU 과부하·메모리 부족 동시 발생\n"
            << "  CPU ";
        if (combined->cpu_usage) {
            out << *combined->cpu_usage << '%';
        } else {
            out << "측정값 없음";
        }
        out << " (" << (combined->cpu_overload_active ? "이상 유지" : "복구") << ") | 메모리 ";
        if (combined->memory_usage) {
            out << *combined->memory_usage << '%';
        } else {
            out << "측정값 없음";
        }
        if (combined->memory_available_bytes) {
            out << ", 가용 " << static_cast<double>(*combined->memory_available_bytes) / bytes_per_mib
                << " MiB";
        }
        out << " (" << (combined->memory_pressure_active ? "이상 유지" : "복구") << ")\n";
        return;
    }
    const auto& measurement = *event.measurement;
    if (const auto& memory = event.memory) {
        out << "메모리 부족 | 사용률 " << measurement.observed << "% | 가용 "
            << static_cast<double>(memory->available_bytes) / bytes_per_mib << " MiB\n"
            << "  " << (event.opened ? "감지 기준" : "복구 기준")
            << " (사용률 " << measurement.threshold
            << (event.opened ? "% 이상 및 가용 " : "% 이하 또는 가용 ")
            << static_cast<double>(memory->threshold_bytes) / bytes_per_mib
            << (event.opened ? " MiB 이하)" : " MiB 이상)")
            << " 연속 " << measurement.required_consecutive_samples << "회\n";
        return;
    }
    const char* unit = unitLabel(measurement.unit).console;
    if (event.cpu_baseline) {
        out << (event.cpu_baseline->scope == BaselineScope::peers
                    ? "그룹 내 CPU 사용률 편차" : "평소 대비 CPU 사용률 증가");
    } else if (event.metric == "disk_usage") {
        out << "저장공간 부족 (" << event.resource << ')';
    } else {
        constexpr std::pair<std::string_view, std::string_view> labels[] = {
            {"cpu_usage", "CPU 지속 과부하"}, {"gpu_usage", "GPU 고사용률 지속"},
            {"gpu_temperature", "GPU 고온"}, {"disk_read_spike", "디스크 읽기 처리량 증가"},
            {"disk_write_spike", "디스크 쓰기 처리량 증가"}, {"network_upload_spike", "네트워크 송신량 증가"},
            {"network_download_spike", "네트워크 수신량 증가"}, {"network_upload_drop", "네트워크 송신량 감소"},
            {"network_download_drop", "네트워크 수신량 감소"},
        };
        const auto label = std::ranges::find_if(labels, [&](const auto& entry) {
            return entry.first == event.metric;
        });
        out << (label != std::end(labels) ? label->second : event.metric);
        if (event.resource != "cpu" && event.resource != "network") {
            out << " (" << event.resource << ')';
        }
    }
    out << " | 측정 " << measurement.observed << unit << " / "
        << (event.opened ? "감지 기준 " : "복구 기준 ")
        << measurement.threshold << unit << (measurement.at_least ? " 이상" : " 이하")
        << " 연속 " << measurement.required_consecutive_samples << "회\n";
    if (measurement.baseline) {
        out << "  평소 중앙값 " << *measurement.baseline << unit << '\n';
    }
    if (const auto& baseline = event.cpu_baseline) {
        out << "  해당 PC CPU " << baseline->cpu_usage << "% | ";
        if (baseline->scope == BaselineScope::peers) {
            out << "비교 PC " << baseline->count << "대";
        } else {
            out << "해당 PC의 기준 관측 " << baseline->count << "회";
        }
        out << " 중앙값 " << baseline->median << "%\n";
    }
}

void printSummary(const std::vector<AnomalyEvent>& events) {
    auto& out = std::cout;
    if (events.empty()) {
        out << "감지된 이상이 없습니다.\n";
        return;
    }
    const auto combined_events = std::ranges::count_if(events, [](const auto& event) {
        return event.combined.has_value();
    });
    const auto combined_opened = std::ranges::count_if(events, [](const auto& event) {
        return event.combined && event.opened;
    });
    const auto opened = std::ranges::count(events, true, &AnomalyEvent::opened) - combined_opened;
    out << "\n이상 감지 " << opened << "건 | 복구 " << events.size() - combined_events - opened << "건\n";
    if (combined_events > 0) {
        out << "복합 이상 감지 " << combined_opened << "건 | 복합 이상 종료 "
            << combined_events - combined_opened << "건\n";
    }
}

void runLive(const std::string& pc_id, const std::string& group_id, bool json) {
    DWORD console_mode;
    if (GetConsoleMode(GetStdHandle(STD_INPUT_HANDLE), &console_mode)) {
        throw std::runtime_error("Agent.exe --standalone의 출력을 파이프로 연결하세요.");
    }
    std::cin.tie(nullptr);
    if (!json) {
        std::cout << "Agent 실시간 이상탐지 시작 | " << pc_id << " | 그룹 " << group_id
                  << "\n\n" << std::flush;
    }

    std::size_t line_number = 0;
    const auto next_sample = [&]() -> std::optional<Sample> {
        std::string line;
        while (std::getline(std::cin, line)) {
            std::string_view record(line);
            if (++line_number == 1 && record.starts_with("\xef\xbb\xbf")) {
                record.remove_prefix(3);
            }
            try {
                if (auto metric = parseMetricRecord(record)) {
                    return Sample{pc_id, std::move(*metric)};
                }
            } catch (const std::invalid_argument& error) {
                std::cerr << "입력 " << line_number << "행 건너뜀. " << error.what() << '\n';
            }
        }
        if (!std::cin.eof()) {
            throw std::runtime_error("Agent 실시간 입력을 읽지 못했습니다.");
        }
        return std::nullopt;
    };
    monitorLive(next_sample, [&](const Sample& sample) {
        if (!json) {
            constexpr unsigned metrics = demo_cpu | demo_memory | demo_volume |
                                         demo_disk_io | demo_gpu | demo_network;
            printSamples(*sample.metric.timestamp, std::span<const Sample>(&sample, 1), metrics, false);
        }
    }, [&](const AnomalyEvent& event) {
        if (json) {
            printJson(event, group_id, false);
        } else {
            printConsoleEvent(event, false);
        }
        std::cout.flush();
    });
}

constexpr auto usage = "사용법: AnomalyDetection [--json] [--group 그룹ID] "
                       "(시연 옵션 | --source PC_ID=로그경로 ... | --live PC_ID)\n"
                       "시연 옵션: --demo, --demo-history, --demo-memory, --demo-combined, "
                       "--demo-disk-io, --demo-gpu, --demo-network\n"
                       "시연에 --realtime 추가: 모의 데이터를 실제 1초 간격으로 재생\n"
                       "실제 Agent: Agent.exe --standalone | AnomalyDetection.exe --live PC_ID";

} // namespace

int wmain(int argc, wchar_t* argv[]) {
    const ConsoleEncoding console_encoding;
    std::cout.imbue(std::locale::classic());
    try {
        std::string group_id = "lab";
        std::vector<std::pair<std::string, std::filesystem::path>> sources;
        std::set<std::string> pc_ids;
        const DemoScenario* scenario = nullptr;
        std::optional<std::string> live_pc;
        bool json = false;
        bool realtime = false;
        for (int index = 1; index < argc; ++index) {
            const std::wstring_view argument(argv[index]);
            if (argument == L"--help") {
                std::cout << usage << '\n';
                return 0;
            }
            if (const auto found = std::ranges::find(scenarios, argument, &DemoScenario::argument);
                found != scenarios.end()) {
                if (scenario != nullptr && scenario != &*found) {
                    throw std::runtime_error(usage);
                }
                scenario = &*found;
                continue;
            }
            if (argument == L"--json") {
                json = true;
                continue;
            }
            if (argument == L"--realtime") {
                realtime = true;
                continue;
            }
            if (argument == L"--group" && index + 1 < argc) {
                group_id = toUtf8(argv[++index]);
                continue;
            }
            if (argument == L"--live" && index + 1 < argc && !live_pc) {
                live_pc = toUtf8(argv[++index]);
                if (live_pc->empty() || live_pc->front() == '-') {
                    throw std::runtime_error("--live 뒤에 PC 식별자를 입력하세요.");
                }
                continue;
            }
            if (argument == L"--source" && index + 1 < argc) {
                const std::wstring_view source(argv[++index]);
                const auto separator = source.find(L'=');
                if (separator == std::wstring_view::npos || separator == 0 || separator + 1 == source.size()) {
                    throw std::runtime_error("로그는 PC_ID=로그경로 형식으로 입력하세요.");
                }
                auto pc_id = toUtf8(source.substr(0, separator));
                if (!pc_ids.insert(pc_id).second) {
                    throw std::runtime_error("PC ID는 한 번씩만 지정하세요.");
                }
                sources.emplace_back(std::move(pc_id), source.substr(separator + 1));
                continue;
            }
            throw std::runtime_error(usage);
        }
        const bool use_logs = !sources.empty();
        const bool simulated = scenario != nullptr;
        if (static_cast<int>(simulated) + use_logs + live_pc.has_value() != 1 || group_id.empty()) {
            throw std::runtime_error(usage);
        }
        if (realtime && !simulated) {
            throw std::runtime_error("--realtime은 모의 시연 옵션과 함께 사용하세요.");
        }
        if (live_pc) {
            runLive(*live_pc, group_id, json);
            return std::cout ? 0 : 1;
        }
        auto samples = simulated ? scenario->samples() : std::vector<Sample>{};
        for (const auto& [pc_id, path] : sources) {
            appendLog(samples, pc_id, path);
        }
        if (!json) {
            std::cout << (simulated ? scenario->title : "Agent 로그 이상탐지 결과")
                      << " | 그룹 " << group_id << "\n";
            if (realtime) {
                std::cout << "실시간 시연 시작 (모의 관측 1초 간격)\n";
            }
            std::cout << '\n' << std::flush;
        }
        std::function<void(std::uint64_t, std::span<const Sample>)> before_bucket;
        if (realtime) {
            const auto started = std::chrono::steady_clock::now();
            before_bucket = [started, json, metrics = scenario->metrics](std::uint64_t second,
                                                                         std::span<const Sample> bucket) {
                const auto offset = second - demo_start_ms / 1000;
                std::this_thread::sleep_until(started + std::chrono::seconds(static_cast<std::int64_t>(offset)));
                if (!json) {
                    printSamples(second * 1000, bucket, metrics, true);
                }
            };
        }
        const auto events = replay(std::move(samples), before_bucket, [&](const AnomalyEvent& event) {
            if (json) {
                printJson(event, group_id, simulated);
            } else {
                printConsoleEvent(event, simulated);
            }
            if (realtime) {
                std::cout.flush();
            }
        });
        if (!json) {
            printSummary(events);
        }
        std::cout.flush();
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
    return std::cout ? 0 : 1;
}
