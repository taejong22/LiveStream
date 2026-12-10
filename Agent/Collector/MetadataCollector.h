#pragma once

#include "Common/PcMetadata.h"
#include "Common/Platform.h"

#include <memory>

class MetadataCollector {
public:
	virtual ~MetadataCollector() = default;

	[[nodiscard]]
	PcMetadata collectMetadata();

	virtual std::optional<std::string> collectCpuModel() = 0;
	virtual std::optional<std::uint32_t> collectLogicalProcessorCount() = 0;
	virtual std::optional<std::uint64_t> collectMemory() = 0;
	virtual std::optional<std::vector<DiskInfo>> collectDisks() = 0;
	virtual std::optional<std::vector<NetworkAdapter>> collectNetwork() = 0;
	virtual std::optional<std::string> collectOSVersion() = 0;
	virtual std::optional<std::vector<GpuInfo>> collectGpu();

private:

};