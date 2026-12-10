#pragma once

#include "MetadataCollector.h"
#include "MetricCollector.h"

#include <memory>

[[nodiscard]]
std::unique_ptr<MetadataCollector> createMetadataCollector();

[[nodiscard]]
std::unique_ptr<MetricCollector> createMetricCollector();
