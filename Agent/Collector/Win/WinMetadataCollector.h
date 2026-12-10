#pragma once

#include "Collector/MetadataCollector.h"

#include <unordered_set>

class WinMetadataCollector final : public MetadataCollector {
public:
	struct Snapshot {
		PcMetadata metadata;
		bool disks_complete = false;
		bool network_complete = false;
		bool gpus_complete = false;
		std::unordered_set<std::string> adapters_without_ip;
	};

	WinMetadataCollector();

	[[nodiscard]]
	Snapshot collectSnapshot();

	std::optional<std::string> collectCpuModel() override;
	std::optional<std::uint32_t> collectLogicalProcessorCount() override;
	std::optional<std::uint64_t> collectMemory() override;
	std::optional<std::vector<DiskInfo>> collectDisks() override;
	std::optional<std::vector<NetworkAdapter>> collectNetwork() override;
	std::optional<std::string> collectOSVersion() override;
	std::optional<std::vector<GpuInfo>> collectGpu() override;
private:
	std::optional<std::vector<DiskInfo>> collectDisks(bool& complete);
	std::optional<std::vector<NetworkAdapter>> collectNetwork(bool& complete,
		std::unordered_set<std::string>& adapters_without_ip);
	std::optional<std::vector<GpuInfo>> collectGpu(bool& complete);

#if defined(_M_X64) || defined(_M_IX86)
	[[nodiscard]]
	std::optional<std::string> collectCpuModelCpuid();
#endif

	[[nodiscard]]
	std::optional<std::string> collectCpuModelWmi();
};