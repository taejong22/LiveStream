#pragma once

#include <Windows.h>

#include <optional>
#include <string>
#include <string_view>

[[nodiscard]]
std::optional<std::string> deviceInstanceId(std::wstring_view instance_id);

[[nodiscard]]
std::optional<std::string> gpuInstanceId(LUID luid);
