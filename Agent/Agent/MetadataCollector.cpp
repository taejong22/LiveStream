#include "Collector/MetadataCollector.h"

PcMetadata MetadataCollector::collectMetadata() {
	PcMetadata metadata{};

	// OS ÆÇº°
	metadata.os_type = detectOS();

	// CPU
	metadata.cpu_model = collectCpuModel();
	metadata.logical_processor_count = collectLogicalProcessorCount();

	// Memory
	metadata.total_memory = collectMemory();

	// Disk
	metadata.disks = collectDisks();

	// Network
	metadata.network_interfaces = collectNetwork();

	metadata.os_version = collectOSVersion();
	metadata.gpus = collectGpu();

	return metadata;
}

std::optional<std::vector<GpuInfo>> MetadataCollector::collectGpu() {
	return std::nullopt;
}