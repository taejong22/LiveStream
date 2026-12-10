#include "ConsoleDisplay.h"

#include <windows.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <deque>
#include <format>
#include <string_view>
#include <unordered_map>
#include <utility>

namespace {

using namespace std::chrono;
using namespace std::chrono_literals;

constexpr std::size_t eventLimit = 32;
constexpr std::string_view na = "N/A";
constexpr std::wstring_view accent = L"1;96";
constexpr std::wstring_view muted = L"90";
constexpr std::wstring_view green = L"92";
constexpr std::wstring_view yellow = L"93";
constexpr std::wstring_view red = L"91";

struct PcView {
    std::uint64_t pcId = 0;
    std::uint64_t generation = 0;
    bool online = false;
    std::shared_ptr<const PcMetadata> metadata;
    std::shared_ptr<const Metric> metric;
    std::uint64_t metadataReceived = 0;
    std::uint64_t metricReceived = 0;
    std::uint64_t metricGeneration = 0;
    std::uint64_t lastDataReceived = 0;

    bool stale() const { return metric && (!online || metricGeneration != generation); }
};

struct Event {
    std::uint64_t received = 0;
    std::uint64_t pcId = 0;
    std::string message;
};

struct Line {
    std::string text;
    std::wstring_view color = L"0";
};

std::uint64_t epochMs() {
    return static_cast<std::uint64_t>(floor<milliseconds>(system_clock::now()).time_since_epoch().count());
}

std::string timestamp(std::uint64_t value, bool full = true) {
    if (!value) {
        return std::string(na);
    }
    const sys_time<milliseconds> time{milliseconds{value}};
    return full ? std::format("{:%F %T} UTC", time) : std::format("{:%T}", floor<seconds>(time));
}

std::string elapsed(std::uint64_t seconds) {
    if (seconds >= 86400) {
        return std::format("{}d {:02}:{:02}:{:02}", seconds / 86400, seconds / 3600 % 24,
            seconds / 60 % 60, seconds % 60);
    }
    return std::format("{:02}:{:02}:{:02}", seconds / 3600, seconds / 60 % 60, seconds % 60);
}

std::string number(std::optional<float> value, std::string_view unit) {
    return value && std::isfinite(*value) ? std::format("{:.1f}{}", *value, unit) : std::string(na);
}

std::string bytes(std::optional<std::uint64_t> value, std::string_view suffix = {}) {
    if (!value) {
        return std::string(na);
    }
    constexpr std::string_view units[]{"B", "KiB", "MiB", "GiB", "TiB", "PiB", "EiB"};
    auto size = static_cast<double>(*value);
    std::size_t unit = 0;
    while (size >= 1024 && unit + 1 < std::size(units)) {
        size /= 1024;
        ++unit;
    }
    return std::format("{:.2f} {}{}", size, units[unit], suffix);
}

std::string_view name(const std::optional<std::string>& value, std::string_view fallback = na) {
    return value && !value->empty() ? std::string_view(*value) : fallback;
}

std::string bar(std::optional<float> value) {
    constexpr int width = 14;
    const bool valid = value && std::isfinite(*value);
    const auto filled = valid ? std::lround(std::clamp(*value, 0.f, 100.f) * width / 100) : 0;
    return std::format("[{}{}] {}", std::string(filled, '#'),
        std::string(width - filled, valid ? '.' : '-'), number(value, "%"));
}

std::wstring_view usageColor(std::optional<float> value, bool stale) {
    if (stale || !value) {
        return muted;
    }
    return *value >= 90 ? red : (*value >= 70 ? yellow : green);
}

std::optional<float> maxGpu(const Metric* metric) {
    std::optional<float> result;
    if (metric && metric->gpus) {
        for (const auto& gpu : *metric->gpus) {
            if (gpu.gpu_usage > result) {
                result = gpu.gpu_usage;
            }
        }
    }
    return result;
}

std::string_view offlineMessage(OfflineReason reason) {
    switch (reason) {
    case OfflineReason::goodbye: return "Normal shutdown (GOODBYE)";
    case OfflineReason::heartbeatTimeout: return "Heartbeat timeout";
    case OfflineReason::initializationTimeout: return "Initialization timeout";
    case OfflineReason::rejected: return "Connection closed after rejection";
    case OfflineReason::shutdown: return "Server shutdown";
    default: return "Connection lost or closed";
    }
}

std::string diagnosticMessage(const SessionDiagnostic& diagnostic, std::uint64_t pcId) {
    const std::string_view code(diagnostic.code.data());
    if (code == "AUTH_FAILED") {
        return "Registration failed (AUTH_FAILED)";
    }
    if (code == "BUSY") {
        return pcId ? "Storage queue busy" : "Registration failed (storage queue busy)";
    }
    return std::format("{} (connection {})", code, diagnostic.connectionId);
}

template<typename Info, typename Sample, typename Show>
void showDevices(const std::optional<std::vector<Info>>& info, const std::optional<std::vector<Sample>>& samples,
    std::string Info::* infoId, std::string Sample::* sampleId, Show show) {
    std::unordered_map<std::string_view, const Sample*> byId;
    if (samples) {
        for (const auto& sample : *samples) {
            byId.emplace(sample.*sampleId, &sample);
        }
    }
    if (info) {
        for (const auto& device : *info) {
            auto match = byId.extract(device.*infoId);
            show(&device, match.empty() ? nullptr : match.mapped());
        }
    }
    if (samples) {
        for (const auto& sample : *samples) {
            if (byId.contains(sample.*sampleId)) {
                show(nullptr, &sample);
            }
        }
    }
}

std::vector<Line> detail(const PcView& pc) {
    const PcMetadata emptyMetadata{};
    const Metric emptyMetric{};
    const auto& metadata = pc.metadata ? *pc.metadata : emptyMetadata;
    const auto& metric = pc.metric ? *pc.metric : emptyMetric;
    const auto& network = metric.network;
    const bool stale = pc.stale();
    const auto emphasized = [stale](auto value) { return usageColor(value, stale); };
    std::vector<Line> lines{
        {std::format("CPU     {}", name(metadata.cpu_model))},
        {std::format("        {}   Temp {}", bar(metric.cpu.cpu_usage),
            number(metric.cpu.cpu_temperature, " C")), emphasized(metric.cpu.cpu_usage)},
        {std::format("Memory  {}   Used {} / {}", bar(metric.memory.memory_usage),
            bytes(metric.memory.memory_used), bytes(metadata.total_memory)), emphasized(metric.memory.memory_usage)},
        {std::format("Uptime  {}", pc.metric ? elapsed(metric.system_uptime) : std::string(na))},
        {std::format("Measured {}", timestamp(metric.timestamp.value_or(0)))},
        {std::format("Received {}", timestamp(pc.metricReceived))},
        {"NETWORK", accent},
        {std::format("Up {}   Down {}   Internet {}", bytes(network.upload_rate, "/s"),
            bytes(network.download_rate, "/s"),
            network.connection_status ? (*network.connection_status ? "Connected" : "Disconnected") : na)},
        {std::format("RTT {}   Jitter {}   Packet loss {}", number(network.rtt, " ms"),
            number(network.jitter, " ms"), number(network.packet_loss, "%"))},
        {"GPU", accent},
    };
    const auto gpuStart = lines.size();
    showDevices(metadata.gpus, metric.gpus, &GpuInfo::gpu_id, &GpuMetric::gpu_id,
        [&](const GpuInfo* info, const GpuMetric* sample) {
            const auto& id = info ? info->gpu_id : sample->gpu_id;
            const auto usage = sample ? sample->gpu_usage : std::nullopt;
            lines.push_back({std::format("GPU     {}", info ? name(info->gpu_model, id) : id)});
            lines.push_back({std::format("        {}   Temp {}", bar(usage),
                number(sample ? sample->temperature : std::nullopt, " C")), emphasized(usage)});
            lines.push_back({std::format("        Dedicated memory used {} / {}",
                bytes(sample ? sample->memory_used : std::nullopt), bytes(info ? info->memory_total : std::nullopt))});
        });
    if (lines.size() == gpuStart) {
        lines.push_back({metadata.gpus && metric.gpus ? "None" : "N/A", muted});
    }

    lines.push_back({"PHYSICAL DISKS", accent});
    const auto diskStart = lines.size();
    showDevices(metadata.disks, metric.disk.physical_disks, &DiskInfo::disk_id, &DiskIo::disk_id,
        [&](const DiskInfo* info, const DiskIo* sample) {
            const auto& id = info ? info->disk_id : sample->disk_id;
            lines.push_back({std::format("Disk    {}", info ? name(info->disk_model, id) : id)});
            lines.push_back({std::format("        Read {}   Write {}",
                bytes(sample ? sample->disk_read_rate : std::nullopt, "/s"),
                bytes(sample ? sample->disk_write_rate : std::nullopt, "/s"))});
        });
    if (lines.size() == diskStart) {
        lines.push_back({metadata.disks && metric.disk.physical_disks ? "None" : "N/A", muted});
    }

    lines.push_back({"LOGICAL VOLUMES", accent});
    if (metric.disk.volumes && !metric.disk.volumes->empty()) {
        for (const auto& volume : *metric.disk.volumes) {
            lines.push_back({std::format("{}   {}", bar(volume.disk_usage), volume.volume_id), emphasized(volume.disk_usage)});
        }
    } else {
        lines.push_back({metric.disk.volumes ? "None" : "N/A", muted});
    }
    return lines;
}

std::wstring fitLine(std::string_view text, int maxColumns) {
    const auto size = static_cast<int>(text.size());
    if (!size) {
        return {};
    }
    const int count = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(), size, nullptr, 0);
    if (count <= 0) {
        return maxColumns >= 3 ? L"N/A" : L"";
    }
    std::wstring result(static_cast<std::size_t>(count), L'\0');
    MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(), size, result.data(), count);
    std::size_t index = 0;
    for (int columns = 0; index < result.size();) {
        auto& ch = result[index];
        if (ch < 0x20 || (ch >= 0x7f && ch <= 0x9f)) {
            ch = L' ';
        }
        const int width = ch <= 0x7f ? 1 : 2;
        if (columns + width > maxColumns) {
            break;
        }
        columns += width;
        index += ch >= 0xd800 && ch <= 0xdbff && index + 1 < result.size() ? 2 : 1;
    }
    result.resize(index);
    return result;
}

bool writeConsole(HANDLE output, std::wstring_view text) {
    const auto size = static_cast<DWORD>(text.size());
    DWORD written = 0;
    return WriteConsoleW(output, text.data(), size, &written, nullptr) && size == written;
}

class Screen {
public:
    explicit Screen(HANDLE output) : output(output) {}

    bool enter() {
        CONSOLE_SCREEN_BUFFER_INFO buffer{};
        if (!GetConsoleMode(output, &mode) || !GetConsoleScreenBufferInfo(output, &buffer)
            || !GetConsoleCursorInfo(output, &cursor)
            || !SetConsoleMode(output, mode | ENABLE_VIRTUAL_TERMINAL_PROCESSING | ENABLE_PROCESSED_OUTPUT)) {
            return false;
        }
        attributes = buffer.wAttributes;
        entered = true;
        return writeConsole(output, L"\x1b[?1049h\x1b[?25l");
    }

    ~Screen() {
        if (entered) {
            writeConsole(output, L"\x1b[0m\x1b[?1049l");
            SetConsoleTextAttribute(output, attributes);
            SetConsoleCursorInfo(output, &cursor);
            SetConsoleMode(output, mode);
        }
    }

    bool render(const std::vector<Line>& lines, int width, std::size_t height) const {
        std::wstring frame = L"\x1b[0m";
        const auto count = std::min(lines.size(), height);
        for (std::size_t index = 0; index < count; ++index) {
            frame += std::format(L"\x1b[{};1H\x1b[{}m{}\x1b[0m\x1b[K",
                index + 1, lines[index].color, fitLine(lines[index].text, width - 1));
        }
        if (count < height) {
            frame += std::format(L"\x1b[{};1H\x1b[J", count + 1);
        }
        return writeConsole(output, frame);
    }

private:
    HANDLE output;
    DWORD mode = 0;
    WORD attributes = 0;
    CONSOLE_CURSOR_INFO cursor{};
    bool entered = false;
};

struct Navigation {
    std::uint64_t selected = 0;
    std::size_t detailPage = 0;
    int rowDelta = 0;
    int pageDelta = 0;

    bool read(HANDLE& input) {
        if (input == INVALID_HANDLE_VALUE) {
            return false;
        }
        std::array<INPUT_RECORD, 32> records{};
        DWORD count = 0;
        if (!PeekConsoleInputW(input, records.data(), static_cast<DWORD>(records.size()), &count)
            || (count && !ReadConsoleInputW(input, records.data(), count, &count))) {
            input = INVALID_HANDLE_VALUE;
            return false;
        }
        for (DWORD index = 0; index < count; ++index) {
            if (records[index].EventType != KEY_EVENT || !records[index].Event.KeyEvent.bKeyDown) {
                continue;
            }
            switch (records[index].Event.KeyEvent.wVirtualKeyCode) {
            case VK_UP: --rowDelta; break;
            case VK_DOWN: ++rowDelta; break;
            case VK_PRIOR: --pageDelta; break;
            case VK_NEXT: ++pageDelta; break;
            default: break;
            }
        }
        return rowDelta || pageDelta;
    }

    static std::size_t move(std::size_t index, int delta, std::size_t maxIndex) {
        if (delta < 0) {
            return index - std::min(index, static_cast<std::size_t>(-delta));
        }
        return index + std::min(maxIndex - index, static_cast<std::size_t>(delta));
    }
};

} // namespace

struct ConsoleDisplay::State {
    explicit State(HANDLE output) : output(output) {}

    HANDLE output;
    std::atomic_bool running{false};
    std::mutex mutex;
    std::unordered_map<std::uint64_t, PcView> pcs;
    std::deque<Event> events;
    std::jthread thread;

    void appendEvent(Event event) {
        if (events.size() == eventLimit) {
            events.pop_front();
        }
        events.push_back(std::move(event));
    }

    void observe(StorageQueue::Work& work) {
        if (!work.loss.empty()) {
            Event overflow{epochMs(), 0, std::format("Storage queue full  Metric {}  Metadata {}  Register {}  Diagnostics {}",
                work.loss.droppedMetrics, work.loss.rejectedMetadata, work.loss.rejectedRegistrations,
                work.loss.droppedDiagnostics)};
            const std::lock_guard lock(mutex);
            appendEvent(std::move(overflow));
        }
        if (!work.record) {
            return;
        }
        auto& record = *work.record;
        if (const auto* diagnostic = std::get_if<SessionDiagnostic>(&record.data)) {
            Event event{record.receivedAtMs, record.pcId, diagnosticMessage(*diagnostic, record.pcId)};
            const std::lock_guard lock(mutex);
            appendEvent(std::move(event));
            return;
        }

        std::shared_ptr<const PcMetadata> metadata;
        std::shared_ptr<const Metric> metric;
        if (auto* payload = std::get_if<PcMetadata>(&record.data)) {
            metadata = std::make_shared<const PcMetadata>(std::move(*payload));
        } else if (auto* sample = std::get_if<Metric>(&record.data)) {
            metric = std::make_shared<const Metric>(std::move(*sample));
        }
        const std::lock_guard lock(mutex);
        if (const auto* status = std::get_if<PcState>(&record.data); status && *status == PcState::online) {
            auto [entry, inserted] = pcs.try_emplace(record.pcId);
            auto& pc = entry->second;
            if (record.generation > pc.generation) {
                pc.pcId = record.pcId;
                pc.generation = record.generation;
                pc.online = true;
                appendEvent({record.receivedAtMs, record.pcId, inserted ? "Registered" : "Reconnected"});
            }
            return;
        }
        const auto entry = pcs.find(record.pcId);
        if (entry == pcs.end() || entry->second.generation != record.generation || !entry->second.online) {
            return;
        }
        auto& pc = entry->second;
        if (std::holds_alternative<PcState>(record.data)) {
            pc.online = false;
            appendEvent({record.receivedAtMs, record.pcId, std::string(offlineMessage(record.offlineReason))});
            return;
        }

        pc.lastDataReceived = std::max(pc.lastDataReceived, record.receivedAtMs);
        if (metadata && record.receivedAtMs >= pc.metadataReceived) {
            pc.metadata.swap(metadata);
            pc.metadataReceived = record.receivedAtMs;
            appendEvent({record.receivedAtMs, record.pcId, "Metadata updated"});
        }
        if (metric && record.receivedAtMs >= pc.metricReceived && (!pc.metric
            || (metric->timestamp >= pc.metric->timestamp
                && (metric->timestamp != pc.metric->timestamp || record.receivedAtMs > pc.metricReceived)))) {
            pc.metric.swap(metric);
            pc.metricReceived = record.receivedAtMs;
            pc.metricGeneration = record.generation;
        }
    }

    std::vector<Line> frame(Navigation& nav, const DisplayCounters& counters, StorageQueue::Usage queue,
        const std::string& endpoint, steady_clock::time_point started, std::size_t height, bool hasInput) {
        const auto read = [](const std::atomic_uint64_t& value) { return value.load(std::memory_order_relaxed); };
        if (height < 13) {
            return {{"IOCP CENTER SERVER  |  " + endpoint, accent}, {"Enlarge the console to view telemetry", muted}};
        }

        const auto eventRows = std::clamp(height / 8, std::size_t{1}, std::size_t{4});
        std::vector<PcView> rows;
        std::vector<Event> recent;
        {
            const std::lock_guard lock(mutex);
            rows.reserve(pcs.size());
            for (const auto& entry : pcs) {
                rows.push_back(entry.second);
            }
            recent.assign(events.end() - std::min(events.size(), eventRows), events.end());
        }
        std::ranges::sort(rows, {}, &PcView::pcId);
        const auto online = std::ranges::count_if(rows, &PcView::online);
        const auto uptime = duration_cast<seconds>(steady_clock::now() - started).count();
        std::vector<Line> lines{
            {std::format("IOCP CENTER SERVER  |  {}  |  Uptime {}", endpoint, elapsed(uptime)), accent},
            {std::format("TCP {}   Auth {}   PCs online {}   offline {}",
                read(counters.connections), read(counters.authenticated), online, rows.size() - online)},
            {std::format("Received  Metadata {}   Metric {}   Heartbeat {}",
                read(counters.metadata), read(counters.metrics), read(counters.heartbeats))},
            {std::format("Metric  Accepted {}   Invalid {}   Queue drops {}",
                read(counters.acceptedMetrics), read(counters.invalidMetrics), read(counters.droppedMetrics))},
            {std::format("Protocol errors {}   Queue {}/{}   Data {}/{}",
                read(counters.protocolErrors), queue.used, queue.capacity, queue.dataUsed, queue.dataCapacity)},
        };

        if (rows.empty()) {
            lines.push_back({"Waiting for an Agent to register", muted});
        } else {
            const auto pcRows = std::min({rows.size(), height - eventRows - 11, height / 6, std::size_t{7}});
            const auto selectedRow = std::ranges::lower_bound(rows, nav.selected, {}, &PcView::pcId);
            const auto previous = std::min(static_cast<std::size_t>(selectedRow - rows.begin()), rows.size() - 1);
            const auto selected = Navigation::move(previous, nav.rowDelta, rows.size() - 1);
            if (nav.selected != rows[selected].pcId) {
                nav.detailPage = 0;
            }
            nav.selected = rows[selected].pcId;
            nav.rowDelta = 0;

            const auto now = epochMs();
            const auto first = std::min(selected / pcRows * pcRows, rows.size() - pcRows);
            lines.push_back({std::format("PCs {}-{} / {}", first + 1, first + pcRows, rows.size()), accent});
            lines.push_back({"  PC ID                STATE       CPU     MEM     GPU    LAST RX", muted});
            for (auto index = first; index < first + pcRows; ++index) {
                const auto& pc = rows[index];
                const auto* sample = pc.metric.get();
                const auto age = pc.lastDataReceived ? std::format("{}s",
                    (now - std::min(now, pc.lastDataReceived)) / 1000) : std::string(na);
                const auto status = pc.online ? (pc.stale() ? "ONLINE*" : "ONLINE") : "OFFLINE";
                lines.push_back({std::format("{} {:<20} {:<8} {:>7} {:>7} {:>7} {:>9}", index == selected ? ">" : " ",
                    pc.pcId, status, number(sample ? sample->cpu.cpu_usage : std::nullopt, "%"),
                    number(sample ? sample->memory.memory_usage : std::nullopt, "%"), number(maxGpu(sample), "%"), age),
                    pc.online ? (pc.stale() ? yellow : green) : muted});
            }

            const auto& pc = rows[selected];
            const auto details = detail(pc);
            const auto available = height > lines.size() + eventRows + 3 ? height - lines.size() - eventRows - 3 : 1;
            const auto pages = (details.size() + available - 1) / available;
            nav.detailPage = Navigation::move(std::min(nav.detailPage, pages - 1), nav.pageDelta, pages - 1);
            nav.pageDelta = 0;
            lines.push_back({std::format("PC {}  |  Detail {}/{}{}", pc.pcId, nav.detailPage + 1, pages,
                pc.stale() ? "  |  LAST KNOWN (stale)" : (!pc.metric ? "  |  Awaiting Metric" : "")), accent});
            const auto offset = nav.detailPage * available;
            lines.insert(lines.end(), details.begin() + offset,
                details.begin() + std::min(offset + available, details.size()));
        }

        lines.push_back({"RECENT EVENTS", accent});
        if (recent.empty()) {
            lines.push_back({"None", muted});
        }
        for (const auto& event : recent) {
            lines.push_back({std::format("{}   {}{}", timestamp(event.received, false),
                event.pcId ? std::format("PC {}  ", event.pcId) : std::string{}, event.message)});
        }
        lines.push_back({hasInput ? "Up/Down Select PC   PgUp/PgDn Details   Ctrl+C Exit"
            : "Console navigation unavailable", muted});
        return lines;
    }

    void render(std::stop_token stop, StorageQueue& queue, const DisplayCounters& counters,
        const std::string& endpoint, bool allowInput) {
        Screen screen(output);
        if (!screen.enter()) {
            return;
        }
        HANDLE input = allowInput ? GetStdHandle(STD_INPUT_HANDLE) : INVALID_HANDLE_VALUE;
        DWORD mode = 0;
        if (!GetConsoleMode(input, &mode)) {
            input = INVALID_HANDLE_VALUE;
        }

        Navigation nav;
        const auto started = steady_clock::now();
        auto next = started;
        while (!stop.stop_requested()) {
            const bool navigate = nav.read(input);
            const auto now = steady_clock::now();
            if (navigate || now >= next) {
                CONSOLE_SCREEN_BUFFER_INFO info{};
                if (!GetConsoleScreenBufferInfo(output, &info)) {
                    return;
                }
                const auto height = static_cast<std::size_t>(info.srWindow.Bottom - info.srWindow.Top + 1);
                const auto width = info.srWindow.Right - info.srWindow.Left + 1;
                if (!screen.render(frame(nav, counters, queue.usage(), endpoint, started, height,
                    input != INVALID_HANDLE_VALUE), width, height)) {
                    return;
                }
                if (now >= next) {
                    next = now + 1s;
                }
            }
            std::this_thread::sleep_for(50ms);
        }
    }
};

ConsoleDisplay::ConsoleDisplay(bool requested) {
    if (requested) {
        const auto output = GetStdHandle(STD_OUTPUT_HANDLE);
        DWORD mode = 0;
        // Redirected output and legacy consoles retain the ordinary log stream.
        if (GetConsoleMode(output, &mode)
            && SetConsoleMode(output, mode | ENABLE_VIRTUAL_TERMINAL_PROCESSING | ENABLE_PROCESSED_OUTPUT)) {
            SetConsoleMode(output, mode);
            state = std::make_unique<State>(output);
        }
    }
}

ConsoleDisplay::~ConsoleDisplay() {
    if (state && state->thread.joinable()) {
        state->thread.request_stop();
        const HANDLE thread = state->thread.native_handle();
        while (WaitForSingleObject(thread, 100) == WAIT_TIMEOUT) {
            CancelSynchronousIo(thread);
        }
        state->thread.join();
    }
}

bool ConsoleDisplay::available() const {
    return state != nullptr;
}

void ConsoleDisplay::start(StorageQueue& queue, const char* address, unsigned short port, bool allowInput) noexcept {
    try {
        state->running.store(true, std::memory_order_relaxed);
        state->thread = std::jthread([this, &queue, endpoint = std::format("{}:{}", address, port), allowInput]
            (std::stop_token stop) {
            try {
                state->render(stop, queue, counters, endpoint, allowInput);
            } catch (...) {
                // The display is optional. The logging sink and server keep running.
            }
            state->running.store(false, std::memory_order_relaxed);
        });
    } catch (...) {
        state->running.store(false, std::memory_order_relaxed);
    }
}

void ConsoleDisplay::observe(StorageQueue::Work& work) noexcept {
    if (state->running.load(std::memory_order_relaxed)) {
        try {
            state->observe(work);
        } catch (...) {
            // A display update must not stop the storage consumer.
        }
    }
}
