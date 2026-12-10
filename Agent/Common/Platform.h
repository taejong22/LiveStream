#pragma once

enum class OperatingSystem {
	Windows,
	Linux,
	MacOS,
	Unknown
};

[[nodiscard]]
constexpr OperatingSystem detectOS() noexcept {
#if defined(_WIN32)
	return OperatingSystem::Windows;
#elif defined(__APPLE__)
	return OperatingSystem::MacOS;
#elif defined(__linux__)
	return OperatingSystem::Linux;
#else
	return OperatingSystem::Unknown;
#endif
}