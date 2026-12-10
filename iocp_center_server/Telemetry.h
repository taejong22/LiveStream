#pragma once

#include "../Agent/Common/Metric.h"
#include "../Agent/Common/PcMetadata.h"

#include <cstdint>
#include <optional>
#include <string_view>

namespace Telemetry {

template<typename Payload>
struct Received {
    Payload payload;
    std::uint64_t receivedAtMs;
};

std::optional<Received<PcMetadata>> readMetadata(std::string_view body, std::uint64_t receivedAtMs);
std::optional<Received<Metric>> readMetric(std::string_view body, std::uint64_t receivedAtMs);

} // namespace Telemetry
