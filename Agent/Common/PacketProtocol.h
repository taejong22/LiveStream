#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>

namespace PacketProtocol {

inline constexpr std::size_t headerSize = 16;
inline constexpr std::size_t maxFrameSize = 65'536;
inline constexpr std::size_t maxBodySize = maxFrameSize - headerSize;
inline constexpr std::size_t maxControlBodySize = 256;
inline constexpr std::uint8_t version = 1;

enum class MessageType : std::uint8_t {
    registerAgent = 0x01,
    metadata = 0x02,
    metric = 0x03,
    heartbeat = 0x04,
    goodbye = 0x05,
    registerOk = 0x81,
    error = 0xFF
};

struct Header {
    MessageType type{};
    std::uint32_t bodySize = 0;
    std::uint64_t pcId = 0;
};

enum class HeaderStatus { valid, invalid, unknownType };

struct DecodedHeader {
    HeaderStatus status = HeaderStatus::invalid;
    Header header{};
};

using HeaderBytes = std::array<char, headerSize>;

constexpr bool isAgentMessage(MessageType type) {
    switch (type) {
    case MessageType::registerAgent:
    case MessageType::metadata:
    case MessageType::metric:
    case MessageType::heartbeat:
    case MessageType::goodbye:
        return true;
    default:
        return false;
    }
}

constexpr HeaderStatus validateHeader(const Header& header) {
    if (header.bodySize > maxBodySize) {
        return HeaderStatus::invalid;
    }

    bool validSize;
    switch (header.type) {
    case MessageType::registerAgent:
    case MessageType::error:
        validSize = header.bodySize > 0 && header.bodySize <= maxControlBodySize;
        break;
    case MessageType::metadata:
    case MessageType::metric:
        validSize = header.bodySize > 0;
        break;
    case MessageType::heartbeat:
    case MessageType::goodbye:
    case MessageType::registerOk:
        validSize = header.bodySize == 0;
        break;
    default:
        return HeaderStatus::unknownType;
    }
    return validSize && (header.pcId != 0 || header.type == MessageType::error)
        ? HeaderStatus::valid : HeaderStatus::invalid;
}

namespace detail {

constexpr std::uint64_t readBigEndian(std::span<const char> bytes) {
    std::uint64_t value = 0;
    for (const char byte : bytes) {
        value = (value << 8) | static_cast<unsigned char>(byte);
    }
    return value;
}

constexpr void writeBigEndian(std::span<char> bytes, std::uint64_t value) {
    for (auto it = bytes.rbegin(); it != bytes.rend(); ++it) {
        *it = static_cast<char>(value & 0xFF);
        value >>= 8;
    }
}

} // namespace detail

constexpr DecodedHeader decodeHeader(std::span<const char, headerSize> bytes) {
    if (bytes[0] != 'M' || bytes[1] != 'P' || bytes[2] != version) {
        return {};
    }
    const Header header{
        static_cast<MessageType>(static_cast<unsigned char>(bytes[3])),
        static_cast<std::uint32_t>(detail::readBigEndian(bytes.subspan<4, 4>())),
        detail::readBigEndian(bytes.subspan<8, 8>())
    };
    return {validateHeader(header), header};
}

constexpr std::optional<HeaderBytes> encodeHeader(const Header& header) {
    if (validateHeader(header) != HeaderStatus::valid) {
        return std::nullopt;
    }
    HeaderBytes bytes{'M', 'P', static_cast<char>(version), static_cast<char>(header.type)};
    auto fields = std::span{bytes};
    detail::writeBigEndian(fields.subspan<4, 4>(), header.bodySize);
    detail::writeBigEndian(fields.subspan<8, 8>(), header.pcId);
    return bytes;
}

} // namespace PacketProtocol
