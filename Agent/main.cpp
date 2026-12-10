#include "Collector/CollectorFactory.h"
#include "Agent/MetadataChangeDetector.h"
#include "Agent/TcpClient.h"
#include "Common/PayloadSerialization.h"

#include <Windows.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <format>
#include <iostream>
#include <mutex>
#include <string_view>
#include <thread>
#include <utility>

namespace {

std::atomic_bool stopping = false;

struct PreviewMetadata {
	std::mutex mutex;
	PcMetadata latest;
};

constexpr std::string_view unavailable = "N/A";

std::string_view displayText(const std::optional<std::string>& value) {
	return value && !value->empty() ? std::string_view(*value) : unavailable;
}

std::string displayNumber(std::optional<float> value, std::string_view unit) {
	return value && std::isfinite(*value) ? std::format("{:.2f}{}", *value, unit) : std::string(unavailable);
}

std::string displayBytes(std::optional<std::uint64_t> bytes, bool rate = false) {
	if (!bytes) {
		return std::string(unavailable);
	}
	constexpr std::string_view units[] = {"B", "KiB", "MiB", "GiB", "TiB", "PiB", "EiB"};
	double value = static_cast<double>(*bytes);
	std::size_t unit = 0;
	while (value >= 1024.0 && unit + 1 < std::size(units)) {
		value /= 1024.0;
		++unit;
	}
	return std::format("{:.2f} {}{}", value, units[unit], rate ? "/s" : "");
}

std::string_view usageColor(std::optional<float> value) {
	if (!value || !std::isfinite(*value)) {
		return "90";
	}
	if (*value >= 90.0f) {
		return "91";
	}
	return *value >= 70.0f ? "93" : "92";
}

std::string usageBar(std::optional<float> value) {
	constexpr int width = 20;
	const bool valid = value && std::isfinite(*value);
	const int filled = valid ? static_cast<int>(std::lround(std::clamp(*value, 0.0f, 100.0f) * width / 100)) : 0;
	return std::format("[{}{}] {:>7}", std::string(filled, '#'),
		std::string(width - filled, valid ? '.' : '-'), displayNumber(value, "%"));
}

std::wstring toWide(std::string_view value) {
	const auto length = static_cast<int>(value.size());
	const int count = MultiByteToWideChar(CP_UTF8, 0, value.data(), length, nullptr, 0);
	std::wstring result(count, L'\0');
	if (count > 0) {
		MultiByteToWideChar(CP_UTF8, 0, value.data(), length, result.data(), count);
	}
	return result;
}

std::string volumeName(const std::string& id) {
	const auto volume = toWide(id);
	std::wstring paths(MAX_PATH, L'\0');
	DWORD required = 0;
	BOOL found = GetVolumePathNamesForVolumeNameW(volume.c_str(), paths.data(),
		static_cast<DWORD>(paths.size()), &required);
	if (!found && GetLastError() == ERROR_MORE_DATA) {
		paths.resize(required);
		found = GetVolumePathNamesForVolumeNameW(volume.c_str(), paths.data(), required, &required);
	}
	// Prefer a drive root when the volume is also mounted in a directory.
	std::wstring_view mount = found ? std::wstring_view(paths.c_str()) : std::wstring_view{};
	for (std::wstring_view path = mount; !path.empty();
		path = std::wstring_view(path.data() + path.size() + 1)) {
		if (path.size() == 3 && path[1] == L':' && path[2] == L'\\') {
			mount = path;
			break;
		}
	}
	if (mount.empty()) {
		return id.starts_with("\\\\?\\") && id.ends_with('\\') ? id.substr(4, id.size() - 5) : id;
	}
	const auto length = static_cast<int>(mount.size());
	const int count = WideCharToMultiByte(CP_UTF8, 0, mount.data(), length, nullptr, 0, nullptr, nullptr);
	std::string result(count, '\0');
	return WideCharToMultiByte(CP_UTF8, 0, mount.data(), length, result.data(), count, nullptr, nullptr) > 0
		? result : id;
}

struct PreviewLine {
	std::string text;
	std::string_view color = "0";
};

class PreviewConsole {
public:
	PreviewConsole() {
		if (GetConsoleMode(output, &original_mode)) {
			interactive = SetConsoleMode(output,
				(original_mode | ENABLE_PROCESSED_OUTPUT | ENABLE_VIRTUAL_TERMINAL_PROCESSING)
				& ~ENABLE_WRAP_AT_EOL_OUTPUT);
		}
	}

	~PreviewConsole() {
		if (interactive) {
			if (entered) {
				write(L"\x1b[0m\x1b[?1049l\x1b[?25h");
			}
			SetConsoleMode(output, original_mode);
		}
	}

	bool render(std::vector<PreviewLine> lines) {
		// Device names can contain control characters. Keep each entry on one line.
		for (auto& line : lines) {
			std::ranges::replace_if(line.text, [](unsigned char c) { return c < 0x20 || c == 0x7f; }, ' ');
		}
		if (!interactive) {
			std::string frame;
			for (const auto& line : lines) {
				frame += line.text + '\n';
			}
			std::cout << frame << '\n' << std::flush;
			return static_cast<bool>(std::cout);
		}

		CONSOLE_SCREEN_BUFFER_INFO screen{};
		if (!GetConsoleScreenBufferInfo(output, &screen)) {
			return false;
		}
		const auto height = static_cast<std::size_t>(screen.srWindow.Bottom - screen.srWindow.Top + 1);
		const int width = screen.srWindow.Right - screen.srWindow.Left + 1;
		if (lines.size() > height) {
			const auto hidden = lines.size() - height + 1;
			lines.resize(height);
			lines.back() = {std::format("{} more lines. Enlarge the terminal to view.", hidden), "90"};
		}
		std::wstring frame = entered ? L"" : L"\x1b[?1049h\x1b[?25l";
		int row = 0;
		for (const auto& line : lines) {
			const auto content = toWide(line.text);
			std::size_t length = 0;
			int columns = 0;
			while (length < content.size()) {
				const wchar_t ch = content[length];
				const bool surrogate = ch >= 0xd800 && ch <= 0xdbff && length + 1 < content.size();
				const int cells = ch <= 0x7f ? 1 : 2;
				if (columns + cells >= width) {
					break;
				}
				columns += cells;
				length += surrogate ? 2 : 1;
			}
			frame += std::format(L"\x1b[{};1H\x1b[{}m", ++row, toWide(line.color));
			frame.append(content, 0, length);
			frame += L"\x1b[0m\x1b[K";
		}
		if (lines.size() < height) {
			frame += std::format(L"\x1b[{};1H\x1b[J", row + 1);
		}
		entered = true;
		return write(frame);
	}

private:
	bool write(std::wstring_view frame) const {
		DWORD written = 0;
		return WriteConsoleW(output, frame.data(), static_cast<DWORD>(frame.size()), &written, nullptr)
			&& written == frame.size();
	}

	HANDLE output = GetStdHandle(STD_OUTPUT_HANDLE);
	DWORD original_mode = 0;
	bool interactive = false;
	bool entered = false;
};

template<typename Info, typename Sample, typename Show>
void showDevices(const std::optional<std::vector<Info>>& inventory, const std::optional<std::vector<Sample>>& samples,
	std::string Info::*info_id, std::string Sample::*sample_id, Show show) {
	if (samples) {
		for (const auto& sample : *samples) {
			const Info* info = nullptr;
			if (inventory) {
				const auto match = std::ranges::find(*inventory, sample.*sample_id, info_id);
				if (match != inventory->end()) {
					info = &*match;
				}
			}
			show(info, &sample);
		}
	}
	if (inventory) {
		for (const auto& info : *inventory) {
			if (!samples || std::ranges::find(*samples, info.*info_id, sample_id) == samples->end()) {
				show(&info, nullptr);
			}
		}
	}
}

std::vector<PreviewLine> previewLines(const PcMetadata& pc, const Metric& metric) {
	using namespace std::chrono;
	const auto updated = metric.timestamp
		? std::format("{:%F %T} UTC", floor<seconds>(sys_time<milliseconds>{milliseconds{*metric.timestamp}}))
		: std::string(unavailable);
	const auto uptime = metric.system_uptime;
	std::vector<PreviewLine> lines{
		{std::format("AGENT PREVIEW   |   {}   |   Ctrl+C to exit", updated), "1;96"},
		{std::format("OS {}   |   Uptime {}d {:02}:{:02}:{:02}", displayText(pc.os_version),
			uptime / 86400, uptime / 3600 % 24, uptime / 60 % 60, uptime % 60)},
		{"CPU & MEMORY", "1;96"},
		{std::format("CPU    {}  {}", usageBar(metric.cpu.cpu_usage), displayText(pc.cpu_model)),
			usageColor(metric.cpu.cpu_usage)},
		{std::format("       Logical processors {}   |   Temp {}",
			pc.logical_processor_count ? std::to_string(*pc.logical_processor_count) : std::string(unavailable),
			displayNumber(metric.cpu.cpu_temperature, " \xc2\xb0" "C"))},
		{std::format("RAM    {}  {} / {}   |   Available {}", usageBar(metric.memory.memory_usage),
			displayBytes(metric.memory.memory_used), displayBytes(pc.total_memory),
			displayBytes(metric.memory.memory_available)), usageColor(metric.memory.memory_usage)},
		{"DISK", "1;96"},
	};
	if (metric.disk.volumes && !metric.disk.volumes->empty()) {
		for (const auto& volume : *metric.disk.volumes) {
			lines.push_back({std::format("Volume {}  {}", usageBar(volume.disk_usage), volumeName(volume.volume_id)),
				usageColor(volume.disk_usage)});
		}
	} else {
		lines.push_back({metric.disk.volumes ? "Volumes  None" : "Volumes  N/A"});
	}

	const auto before_disks = lines.size();
	showDevices(pc.disks, metric.disk.physical_disks, &DiskInfo::disk_id, &DiskIo::disk_id,
		[&](const DiskInfo* info, const DiskIo* sample) {
			const auto model = info ? displayText(info->disk_model) : unavailable;
			const auto& id = info ? info->disk_id : sample->disk_id;
			lines.push_back({std::format("Disk   {}   |   {}", model == unavailable ? id : model,
				displayBytes(info ? info->total_capacity : std::nullopt))});
			lines.push_back({std::format("       Read {}   |   Write {}",
				displayBytes(sample ? sample->disk_read_rate : std::nullopt, true),
				displayBytes(sample ? sample->disk_write_rate : std::nullopt, true))});
		});
	if (lines.size() == before_disks) {
		lines.push_back({pc.disks && metric.disk.physical_disks ? "Disks    None" : "Disks    N/A"});
	}

	lines.push_back({"GPU", "1;96"});
	const auto before_gpus = lines.size();
	showDevices(pc.gpus, metric.gpus, &GpuInfo::gpu_id, &GpuMetric::gpu_id,
		[&](const GpuInfo* info, const GpuMetric* sample) {
			const auto usage = sample ? sample->gpu_usage : std::nullopt;
			const auto model = info ? displayText(info->gpu_model) : unavailable;
			const auto& id = info ? info->gpu_id : sample->gpu_id;
			lines.push_back({std::format("GPU    {}  {}", usageBar(usage), model == unavailable ? id : model),
				usageColor(usage)});
			lines.push_back({std::format("       VRAM {} / {}   |   Temp {}   |   Driver {}",
				displayBytes(sample ? sample->memory_used : std::nullopt),
				displayBytes(info ? info->memory_total : std::nullopt),
				displayNumber(sample ? sample->temperature : std::nullopt, " \xc2\xb0" "C"),
				info ? displayText(info->driver_version) : unavailable)});
		});
	if (lines.size() == before_gpus) {
		lines.push_back({pc.gpus && metric.gpus ? "GPUs     None" : "GPUs     N/A"});
	}

	const auto& network = metric.network;
	lines.push_back({"NETWORK", "1;96"});
	lines.push_back({std::format("Up {}   |   Down {}   |   Status {}",
		displayBytes(network.upload_rate, true), displayBytes(network.download_rate, true),
		network.connection_status ? (*network.connection_status ? "Connected" : "Disconnected") : "N/A")});
	lines.push_back({std::format("RTT {}   |   Jitter {}   |   Loss {}", displayNumber(network.rtt, " ms"),
		displayNumber(network.jitter, " ms"), displayNumber(network.packet_loss, "%"))});
	const auto adapters = pc.network_interfaces ? std::to_string(pc.network_interfaces->size()) : std::string(unavailable);
	lines.back().text += std::format("   |   Adapters {}", adapters);
	return lines;
}

BOOL WINAPI handleConsoleControl(DWORD event) {
	switch (event) {
	case CTRL_C_EVENT:
	case CTRL_BREAK_EVENT:
		stopping.store(true, std::memory_order_relaxed);
		return TRUE;
	default:
		return FALSE;
	}
}

void writeStandaloneRecord(std::string_view type, const std::optional<std::string>& payload,
	std::optional<bool> changed = std::nullopt) {
	static std::mutex output_mutex;
	const std::lock_guard lock(output_mutex);

	if (!payload) {
		std::clog << "Could not serialize " << type << ".\n";
		return;
	}

	std::cout << "{\"type\":\"" << type << '"';
	if (changed.has_value()) {
		std::cout << ",\"changed\":" << (*changed ? "true" : "false");
	}
	std::cout << ",\"payload\":" << *payload << "}\n" << std::flush;
	if (!std::cout) {
		stopping.store(true, std::memory_order_relaxed);
	}
}

void watchMetadata(std::stop_token stop, bool standalone, PreviewMetadata* preview, TcpClient* client) {
	using Clock = std::chrono::steady_clock;
	constexpr auto period = std::chrono::seconds(60);

	WinMetadataCollector collector;
	MetadataChangeDetector detector;
	std::condition_variable_any wake;
	std::mutex mutex;
	std::unique_lock lock(mutex);
	auto deadline = Clock::now();
	bool first = true;

	while (!stop.stop_requested()) {
		auto snapshot = collector.collectSnapshot();
		const bool changed = detector.update(snapshot);
		if (standalone) {
			writeStandaloneRecord("metadata", PayloadSerialization::serializeMetadata(snapshot.metadata), changed);
		} else if (preview) {
			const std::lock_guard publish(preview->mutex);
			preview->latest = std::move(snapshot.metadata);
		} else if (client) {
			if (first || changed) {
				client->publishMetadata(detector.currentMetadata());
			}
		} else if (changed) {
			std::clog << "Metadata changed.\n";
		}
		first = false;

		deadline += period;
		const auto now = Clock::now();
		if (deadline < now) {
			deadline += ((now - deadline) / period + 1) * period;
		}
		wake.wait_until(lock, stop, deadline, [] { return false; });
	}
}

} // namespace

int main(int argc, char* argv[]) {
	const bool standalone = argc == 2 && std::string_view(argv[1]) == "--standalone";
	const bool preview = argc == 2 && std::string_view(argv[1]) == "--preview";
	const bool connect = argc == 3 && std::string_view(argv[1]) == "--connect";
	if (argc != 1 && !standalone && !preview && !connect) {
		std::cerr << "Usage: Agent [--standalone | --preview | --connect <config-file>]\n";
		return 1;
	}
	std::optional<TcpClient::Settings> settings;
	if (connect) {
		settings = TcpClient::loadSettings(argv[2]);
		if (!settings) {
			std::cerr << "Invalid Agent connection configuration. Expected IPv4 port PC_ID token.\n";
			return 1;
		}
	}

	if (!SetConsoleCtrlHandler(handleConsoleControl, TRUE)) {
		return 1;
	}

	bool preview_failed = false;
	if (auto collector = createMetricCollector()) {
		PreviewMetadata metadata;
		std::optional<PreviewConsole> console;
		if (preview) {
			console.emplace();
		}
		std::optional<TcpClient> client;
		if (settings) {
			client.emplace(std::move(*settings));
		}
		std::jthread metadata_monitor(watchMetadata, standalone, preview ? &metadata : nullptr,
			client ? &*client : nullptr);
		using Clock = std::chrono::steady_clock;
		constexpr auto period = std::chrono::seconds(1);
		auto deadline = Clock::now();
		while (!stopping.load(std::memory_order_relaxed)) {
			auto metric = collector->collectMetric();
			if (standalone) {
				writeStandaloneRecord("metric", PayloadSerialization::serializeMetric(metric));
			} else if (console) {
				PcMetadata snapshot;
				{
					const std::lock_guard read(metadata.mutex);
					snapshot = metadata.latest;
				}
				if (!console->render(previewLines(snapshot, metric))) {
					preview_failed = true;
					break;
				}
			} else if (client) {
				client->publishMetric(std::move(metric));
			}

			deadline += period;
			const auto now = Clock::now();
			if (deadline < now) {
				deadline += ((now - deadline) / period + 1) * period;
			}
			std::this_thread::sleep_until(deadline);
		}
		if (client) {
			client->requestStop();
		}
	}

	if (!SetConsoleCtrlHandler(handleConsoleControl, FALSE)) {
		return 1;
	}
	return (standalone && !std::cout) || preview_failed ? 1 : 0;
}
