#pragma once

#include "Common/Metric.h"

class MetricCollector {
public:
	virtual ~MetricCollector() = default;

	[[nodiscard]]
	virtual Metric collectMetric() = 0;
};
