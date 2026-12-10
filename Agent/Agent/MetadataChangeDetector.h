#pragma once

#include "Collector/Win/WinMetadataCollector.h"

class MetadataChangeDetector {
public:
	[[nodiscard]]
	bool update(const WinMetadataCollector::Snapshot& snapshot);

	[[nodiscard]]
	const PcMetadata& currentMetadata() const { return baseline; }

private:
	PcMetadata baseline;
	bool initialized = false;
};
