#pragma once

#include "Common/Metric.h"

#include <chrono>
#include <condition_variable>
#include <mutex>
#include <thread>

class WinOptionalMetrics {
public:
	WinOptionalMetrics();

	void apply(Metric& metric);

private:
	using Clock = std::chrono::steady_clock;

	void collect(std::stop_token stop);

	std::mutex mutex;
	std::condition_variable_any wake;
	Clock::time_point sampled_at{};
	std::optional<std::vector<GpuMetric>> gpus;
	std::optional<bool> internet_connected;
	std::jthread worker;
};
