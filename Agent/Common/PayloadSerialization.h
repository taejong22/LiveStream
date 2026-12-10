#pragma once

#include "Metric.h"
#include "PcMetadata.h"

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace PayloadSerialization {

struct ErrorResponse {
    std::string code;
    std::uint32_t forType = 0;
};

// Encode a complete UTF-8 JSON payload. An invalid value returns std::nullopt.
[[nodiscard]]
std::optional<std::string> serializeMetadata(const PcMetadata& metadata);

[[nodiscard]]
std::optional<std::string> serializeMetric(const Metric& metric);

// An absent optional member decodes to std::nullopt. Invalid payloads return std::nullopt.
[[nodiscard]]
std::optional<PcMetadata> deserializeMetadata(std::string_view payload);

[[nodiscard]]
std::optional<Metric> deserializeMetric(std::string_view payload);

[[nodiscard]]
std::optional<std::string> serializeRegistrationToken(std::string_view token);

[[nodiscard]]
std::optional<std::string> deserializeRegistrationToken(std::string_view payload);

[[nodiscard]]
std::optional<ErrorResponse> deserializeError(std::string_view payload);

} // namespace PayloadSerialization
