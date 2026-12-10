#include "CollectorFactory.h"

/* OS 종류에 따라 필요한 헤더 파일을 include. factory 개념 */
#if defined(_WIN32)
	#include "Collector/Win/WinMetadataCollector.h"
	#include "Collector/Win/WinMetricCollector.h"
#elif defined(__linux__)
	#include "Collector/Linux/LinuxMetadataCollector.h"
#elif defined(__APPLE__)
	#include "Collector/Mac/MacMetadataCollector.h"
#else
	#error Unsupported operating system
#endif

/* 전처리기 지시자를 활용하여 컴파일 타임에 반환값이 정해짐 */
[[nodiscard]]
std::unique_ptr<MetadataCollector> createMetadataCollector() {
#if defined(_WIN32)
	return std::make_unique<WinMetadataCollector>();
#elif defined(__linux__)
	return std::make_unique<LinuxMetadataCollector>();
#elif defined(__APPLE__)
	return std::make_unique<MacMetadataCollector>();
#endif
}

std::unique_ptr<MetricCollector> createMetricCollector() {
#if defined(_WIN32)
	return std::make_unique<WinMetricCollector>();
#else
	return nullptr;
#endif
}
