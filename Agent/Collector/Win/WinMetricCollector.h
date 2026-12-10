#pragma once

#include "Collector/MetricCollector.h"
#include "WinOptionalMetrics.h"

#include <Windows.h>
#include <pdh.h>

#include <chrono>
#include <unordered_map>

class WinMetricCollector final : public MetricCollector {
public:
	WinMetricCollector();
	~WinMetricCollector() override;

	WinMetricCollector(const WinMetricCollector&) = delete;
	WinMetricCollector& operator=(const WinMetricCollector&) = delete;

	Metric collectMetric() override;

private:
	using Clock = std::chrono::steady_clock;

	struct ByteCounters {
		std::optional<std::uint64_t> read;
		std::optional<std::uint64_t> written;
	};

	struct DiskSample {
		DWORD number;
		ByteCounters counters;
	};

	struct NetworkSample {
		Clock::time_point timestamp;
		std::unordered_map<std::uint64_t, ByteCounters> interfaces;
	};

	void collectCpu(CpuMetric& metric, bool counters_available);
	std::optional<std::vector<DiskIo>> collectDisks(bool counters_available, Clock::time_point measured_at);
	void collectNetwork(NetworkMetric& metric);

	PDH_HQUERY query = nullptr;
	PDH_HCOUNTER cpu_counter = nullptr;
	PDH_HCOUNTER disk_read_counter = nullptr;
	PDH_HCOUNTER disk_write_counter = nullptr;

	std::optional<PDH_RAW_COUNTER> previous_cpu;
	std::unordered_map<std::string, DiskSample> previous_disks;
	Clock::time_point previous_disk_time{};
	std::optional<NetworkSample> previous_network;
	WinOptionalMetrics optional_metrics;
};
