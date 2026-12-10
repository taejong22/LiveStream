#include "PayloadSerialization.h"

#include <array>
#include <charconv>
#include <cmath>
#include <limits>
#include <tuple>
#include <type_traits>
#include <utility>

namespace PayloadSerialization {

namespace {

struct Registration {
    std::string token;
};

constexpr auto schema(Registration*) {
    return std::make_tuple(std::pair{"token", &Registration::token});
}

constexpr auto schema(ErrorResponse*) {
    return std::tuple{
        std::pair{"code", &ErrorResponse::code},
        std::pair{"for_type", &ErrorResponse::forType}
    };
}

constexpr auto schema(DiskInfo*) {
    return std::tuple{
        std::pair{"disk_id", &DiskInfo::disk_id},
        std::pair{"disk_model", &DiskInfo::disk_model},
        std::pair{"total_capacity", &DiskInfo::total_capacity},
        std::pair{"disk_type", &DiskInfo::disk_type}
    };
}

constexpr auto schema(NetworkAdapter*) {
    return std::tuple{
        std::pair{"interface_id", &NetworkAdapter::interface_id},
        std::pair{"ip_address", &NetworkAdapter::ip_address},
        std::pair{"mac_address", &NetworkAdapter::mac_address},
        std::pair{"network_interface_name", &NetworkAdapter::network_interface_name},
        std::pair{"link_speed", &NetworkAdapter::link_speed},
        std::pair{"gateways", &NetworkAdapter::gateways},
        std::pair{"dns_servers", &NetworkAdapter::dns_servers}
    };
}

constexpr auto schema(GpuInfo*) {
    return std::tuple{
        std::pair{"gpu_id", &GpuInfo::gpu_id},
        std::pair{"gpu_model", &GpuInfo::gpu_model},
        std::pair{"driver_version", &GpuInfo::driver_version},
        std::pair{"memory_total", &GpuInfo::memory_total}
    };
}

constexpr auto schema(PcMetadata*) {
    return std::tuple{
        std::pair{"cpu_model", &PcMetadata::cpu_model},
        std::pair{"logical_processor_count", &PcMetadata::logical_processor_count},
        std::pair{"gpus", &PcMetadata::gpus},
        std::pair{"total_memory", &PcMetadata::total_memory},
        std::pair{"disks", &PcMetadata::disks},
        std::pair{"os_type", &PcMetadata::os_type},
        std::pair{"os_version", &PcMetadata::os_version},
        std::pair{"network_interfaces", &PcMetadata::network_interfaces}
    };
}

constexpr auto schema(CpuMetric*) {
    return std::tuple{
        std::pair{"cpu_usage", &CpuMetric::cpu_usage},
        std::pair{"cpu_temperature", &CpuMetric::cpu_temperature}
    };
}

constexpr auto schema(MemoryMetric*) {
    return std::tuple{
        std::pair{"memory_usage", &MemoryMetric::memory_usage},
        std::pair{"memory_used", &MemoryMetric::memory_used},
        std::pair{"memory_available", &MemoryMetric::memory_available}
    };
}

constexpr auto schema(DiskIo*) {
    return std::tuple{
        std::pair{"disk_id", &DiskIo::disk_id},
        std::pair{"disk_read_rate", &DiskIo::disk_read_rate},
        std::pair{"disk_write_rate", &DiskIo::disk_write_rate}
    };
}

constexpr auto schema(VolumeMetric*) {
    return std::tuple{
        std::pair{"volume_id", &VolumeMetric::volume_id},
        std::pair{"disk_usage", &VolumeMetric::disk_usage}
    };
}

constexpr auto schema(DiskMetric*) {
    return std::tuple{
        std::pair{"physical_disks", &DiskMetric::physical_disks},
        std::pair{"volumes", &DiskMetric::volumes}
    };
}

constexpr auto schema(NetworkMetric*) {
    return std::tuple{
        std::pair{"rtt", &NetworkMetric::rtt},
        std::pair{"jitter", &NetworkMetric::jitter},
        std::pair{"packet_loss", &NetworkMetric::packet_loss},
        std::pair{"upload_rate", &NetworkMetric::upload_rate},
        std::pair{"download_rate", &NetworkMetric::download_rate},
        std::pair{"connection_status", &NetworkMetric::connection_status}
    };
}

constexpr auto schema(GpuMetric*) {
    return std::tuple{
        std::pair{"gpu_id", &GpuMetric::gpu_id},
        std::pair{"gpu_usage", &GpuMetric::gpu_usage},
        std::pair{"memory_used", &GpuMetric::memory_used},
        std::pair{"temperature", &GpuMetric::temperature}
    };
}

constexpr auto schema(Metric*) {
    return std::tuple{
        std::pair{"cpu", &Metric::cpu},
        std::pair{"memory", &Metric::memory},
        std::pair{"disk", &Metric::disk},
        std::pair{"network", &Metric::network},
        std::pair{"gpus", &Metric::gpus},
        std::pair{"system_uptime", &Metric::system_uptime},
        std::pair{"timestamp", &Metric::timestamp}
    };
}

constexpr auto enumNames(OperatingSystem) {
    return std::array{
        std::pair{OperatingSystem::Windows, "Windows"},
        std::pair{OperatingSystem::Linux, "Linux"},
        std::pair{OperatingSystem::MacOS, "MacOS"},
        std::pair{OperatingSystem::Unknown, "Unknown"}
    };
}

constexpr auto enumNames(DiskType) {
    return std::array{
        std::pair{DiskType::SSD, "SSD"},
        std::pair{DiskType::HDD, "HDD"},
        std::pair{DiskType::Unknown, "Unknown"}
    };
}

template<typename T>
constexpr bool is_optional = false;

template<typename T>
constexpr bool is_optional<std::optional<T>> = true;

template<typename T>
concept PayloadObject = requires(T* value) { schema(value); };

template<typename T>
concept PayloadNumber = std::is_same_v<T, std::uint32_t>
    || std::is_same_v<T, std::uint64_t> || std::is_same_v<T, float>;

bool validUtf8(std::string_view value) {
    for (std::size_t index = 0; index < value.size();) {
        const auto lead = static_cast<unsigned char>(value[index++]);
        if (lead < 0x80) {
            continue;
        }

        unsigned length;
        std::uint32_t code_point;
        std::uint32_t minimum;
        if (lead >= 0xC2 && lead <= 0xDF) {
            length = 1;
            code_point = lead & 0x1F;
            minimum = 0x80;
        } else if (lead >= 0xE0 && lead <= 0xEF) {
            length = 2;
            code_point = lead & 0x0F;
            minimum = 0x800;
        } else if (lead >= 0xF0 && lead <= 0xF4) {
            length = 3;
            code_point = lead & 0x07;
            minimum = 0x10000;
        } else {
            return false;
        }

        if (value.size() - index < length) {
            return false;
        }
        for (unsigned byte = 0; byte < length; ++byte) {
            const auto trailing = static_cast<unsigned char>(value[index++]);
            if ((trailing & 0xC0) != 0x80) {
                return false;
            }
            code_point = (code_point << 6) | (trailing & 0x3F);
        }
        if (code_point < minimum || code_point > 0x10FFFF
            || (code_point >= 0xD800 && code_point <= 0xDFFF)) {
            return false;
        }
    }
    return true;
}

void appendUtf8(std::string& value, std::uint32_t code_point) {
    if (code_point < 0x80) {
        value += static_cast<char>(code_point);
        return;
    }

    unsigned trailing = 1;
    unsigned lead = 0xC0;
    if (code_point >= 0x10000) {
        trailing = 3;
        lead = 0xF0;
    } else if (code_point >= 0x800) {
        trailing = 2;
        lead = 0xE0;
    }

    value += static_cast<char>(lead | (code_point >> (6 * trailing)));
    while (trailing != 0) {
        --trailing;
        value += static_cast<char>(0x80 | ((code_point >> (6 * trailing)) & 0x3F));
    }
}

class JsonWriter {
public:
    template<PayloadObject T>
    std::optional<std::string> serialize(const T& value) {
        if (!write(value)) {
            return std::nullopt;
        }
        return std::move(output);
    }

private:
    bool write(std::string_view value) {
        if (!validUtf8(value)) {
            return false;
        }

        constexpr char hex[] = "0123456789abcdef";
        output += '"';
        for (const unsigned char byte : value) {
            if (byte == '"' || byte == '\\') {
                output += '\\';
                output += static_cast<char>(byte);
            } else if (byte < 0x20) {
                output += "\\u00";
                output += hex[byte >> 4];
                output += hex[byte & 0x0F];
            } else {
                output += static_cast<char>(byte);
            }
        }
        output += '"';
        return true;
    }

    bool write(bool value) {
        output += value ? "true" : "false";
        return true;
    }

    template<PayloadNumber T>
    bool write(T value) {
        if constexpr (std::is_floating_point_v<T>) {
            if (!std::isfinite(value)) {
                return false;
            }
        }

        std::array<char, 64> buffer{};
        const auto [end, error] = std::to_chars(buffer.data(), buffer.data() + buffer.size(), value);
        if (error != std::errc{}) {
            return false;
        }
        output.append(buffer.data(), end);
        return true;
    }

    template<typename T>
        requires std::is_enum_v<T>
    bool write(T value) {
        for (const auto& [candidate, name] : enumNames(value)) {
            if (value == candidate) {
                return write(std::string_view(name));
            }
        }
        return false;
    }

    template<typename T>
    bool write(const std::optional<T>& value) {
        if (value) {
            return write(*value);
        }
        output += "null";
        return true;
    }

    template<typename T>
    bool write(const std::vector<T>& values) {
        output += '[';
        bool first = true;
        for (const auto& value : values) {
            if (!std::exchange(first, false)) {
                output += ',';
            }
            if (!write(value)) {
                return false;
            }
        }
        output += ']';
        return true;
    }

    template<PayloadObject T>
    bool write(const T& value) {
        output += '{';
        bool first = true;
        const auto writeField = [&](const auto& field) {
            if (!std::exchange(first, false)) {
                output += ',';
            }
            if (!write(std::string_view(field.first))) {
                return false;
            }
            output += ':';
            return write(value.*field.second);
        };

        const bool valid = std::apply([&](const auto&... fields) {
            return (writeField(fields) && ...);
        }, schema(static_cast<T*>(nullptr)));
        output += '}';
        return valid;
    }

    std::string output;
};

class JsonReader {
public:
    explicit JsonReader(std::string_view payload) : input(payload) {}

    template<PayloadObject T>
    std::optional<T> deserialize() {
        T value{};
        if (!read(value)) {
            return std::nullopt;
        }
        skipWhitespace();
        if (position != input.size()) {
            return std::nullopt;
        }
        return value;
    }

private:
    char peek() const {
        return position < input.size() ? input[position] : '\0';
    }

    void skipWhitespace() {
        while (peek() == ' ' || peek() == '\t' || peek() == '\r' || peek() == '\n') {
            ++position;
        }
    }

    bool consume(char token) {
        skipWhitespace();
        if (peek() != token) {
            return false;
        }
        ++position;
        return true;
    }

    bool consume(std::string_view literal) {
        skipWhitespace();
        if (!input.substr(position).starts_with(literal)) {
            return false;
        }
        position += literal.size();
        return true;
    }

    bool readHex(std::uint32_t& value) {
        if (input.size() - position < 4) {
            return false;
        }
        const char* start = input.data() + position;
        const char* end = start + 4;
        const auto [parsed, error] = std::from_chars(start, end, value, 16);
        if (error != std::errc{} || parsed != end) {
            return false;
        }
        position += 4;
        return true;
    }

    bool readUnicode(std::string& value) {
        std::uint32_t code_point = 0;
        if (!readHex(code_point)) {
            return false;
        }
        if (code_point >= 0xD800 && code_point <= 0xDBFF) {
            if (!input.substr(position).starts_with("\\u")) {
                return false;
            }
            position += 2;
            std::uint32_t low = 0;
            if (!readHex(low) || low < 0xDC00 || low > 0xDFFF) {
                return false;
            }
            code_point = 0x10000 + ((code_point - 0xD800) << 10) + (low - 0xDC00);
        } else if (code_point >= 0xDC00 && code_point <= 0xDFFF) {
            return false;
        }
        appendUtf8(value, code_point);
        return true;
    }

    bool read(std::string& value) {
        if (!consume('"')) {
            return false;
        }
        while (position < input.size()) {
            const char token = input[position++];
            if (token == '"') {
                return validUtf8(value);
            }
            if (static_cast<unsigned char>(token) < 0x20) {
                return false;
            }
            if (token != '\\') {
                value += token;
                continue;
            }
            if (position == input.size()) {
                return false;
            }
            switch (input[position++]) {
            case '"': value += '"'; break;
            case '\\': value += '\\'; break;
            case '/': value += '/'; break;
            case 'b': value += '\b'; break;
            case 'f': value += '\f'; break;
            case 'n': value += '\n'; break;
            case 'r': value += '\r'; break;
            case 't': value += '\t'; break;
            case 'u':
                if (!readUnicode(value)) {
                    return false;
                }
                break;
            default:
                return false;
            }
        }
        return false;
    }

    bool read(bool& value) {
        if (consume("true")) {
            value = true;
            return true;
        }
        if (consume("false")) {
            value = false;
            return true;
        }
        return false;
    }

    bool readDigits() {
        const auto start = position;
        while (peek() >= '0' && peek() <= '9') {
            ++position;
        }
        return position != start;
    }

    std::string_view numberToken() {
        skipWhitespace();
        const auto start = position;
        if (peek() == '-') {
            ++position;
        }
        if (peek() == '0') {
            ++position;
        } else if (!readDigits()) {
            return {};
        }
        if (peek() == '.') {
            ++position;
            if (!readDigits()) {
                return {};
            }
        }
        if (peek() == 'e' || peek() == 'E') {
            ++position;
            if (peek() == '-' || peek() == '+') {
                ++position;
            }
            if (!readDigits()) {
                return {};
            }
        }
        return input.substr(start, position - start);
    }

    template<PayloadNumber T>
    bool read(T& value) {
        const auto token = numberToken();
        if (token.empty()) {
            return false;
        }
        const char* end = token.data() + token.size();
        const auto [parsed, error] = std::from_chars(token.data(), end, value);
        if (error != std::errc{} || parsed != end) {
            return false;
        }
        if constexpr (std::is_floating_point_v<T>) {
            return std::isfinite(value);
        } else {
            return true;
        }
    }

    template<typename T>
        requires std::is_enum_v<T>
    bool read(T& value) {
        std::string label;
        if (!read(label)) {
            return false;
        }
        for (const auto& [candidate, name] : enumNames(value)) {
            if (label == name) {
                value = candidate;
                return true;
            }
        }
        return false;
    }

    template<typename T>
    bool read(std::optional<T>& value) {
        if (consume("null")) {
            value.reset();
            return true;
        }
        return read(value.emplace());
    }

    template<typename T>
    bool read(std::vector<T>& values) {
        if (!consume('[')) {
            return false;
        }
        if (consume(']')) {
            return true;
        }
        do {
            if (!read(values.emplace_back())) {
                return false;
            }
        } while (consume(','));
        return consume(']');
    }

    template<PayloadObject T, typename... Fields>
    bool readFields(T& value, const Fields&... fields) {
        std::array<bool, sizeof...(Fields)> seen{};
        if (!consume('}')) {
            do {
                std::string name;
                if (!read(name) || !consume(':')) {
                    return false;
                }

                const auto readField = [&](const auto& field, bool& matched) {
                    if (name != field.first || matched) {
                        return false;
                    }
                    matched = true;
                    return read(value.*field.second);
                };
                std::size_t index = 0;
                if (!(readField(fields, seen[index++]) || ...)) {
                    return false;
                }
            } while (consume(','));
            if (!consume('}')) {
                return false;
            }
        }

        std::size_t index = 0;
        return ((seen[index++] || is_optional<std::remove_cvref_t<decltype(value.*fields.second)>>) && ...);
    }

    template<PayloadObject T>
    bool read(T& value) {
        if (!consume('{')) {
            return false;
        }

        return std::apply([&](const auto&... fields) {
            return readFields(value, fields...);
        }, schema(static_cast<T*>(nullptr)));
    }

    std::string_view input;
    std::size_t position = 0;
};

} // namespace

std::optional<std::string> serializeMetadata(const PcMetadata& metadata) {
    return JsonWriter{}.serialize(metadata);
}

std::optional<std::string> serializeMetric(const Metric& metric) {
    return JsonWriter{}.serialize(metric);
}

std::optional<PcMetadata> deserializeMetadata(std::string_view payload) {
    return JsonReader(payload).deserialize<PcMetadata>();
}

std::optional<Metric> deserializeMetric(std::string_view payload) {
    return JsonReader(payload).deserialize<Metric>();
}

std::optional<std::string> serializeRegistrationToken(std::string_view token) {
    return token.empty() ? std::nullopt : JsonWriter{}.serialize(Registration{std::string(token)});
}

std::optional<std::string> deserializeRegistrationToken(std::string_view payload) {
    auto registration = JsonReader(payload).deserialize<Registration>();
    if (!registration || registration->token.empty()) {
        return std::nullopt;
    }
    return std::move(registration->token);
}

std::optional<ErrorResponse> deserializeError(std::string_view payload) {
    auto error = JsonReader(payload).deserialize<ErrorResponse>();
    if (!error || error->code.empty() || error->forType > (std::numeric_limits<std::uint8_t>::max)()) {
        return std::nullopt;
    }
    return error;
}

} // namespace PayloadSerialization
