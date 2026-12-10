#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <WinSock2.h>
#include <WS2tcpip.h>

#include "TcpClient.h"
#include "Common/PacketProtocol.h"
#include "Common/PayloadSerialization.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <fstream>
#include <iostream>
#include <sstream>
#include <utility>

namespace {

namespace protocol = PacketProtocol;
using Clock = std::chrono::steady_clock;
using namespace std::chrono_literals;
using protocol::MessageType;

constexpr auto connectTimeout = 5s;
constexpr auto registerTimeout = 5s;
constexpr auto sendTimeout = 5s;
constexpr auto pollInterval = 50ms;
constexpr auto heartbeatPeriod = 30s;
constexpr auto maxBackoff = 30s;

struct Winsock {
    static int start() {
        WSADATA data{};
        return WSAStartup(MAKEWORD(2, 2), &data);
    }

    const int error = start();
    ~Winsock() { if (error == 0) WSACleanup(); }
};

struct Socket {
    const SOCKET handle = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    ~Socket() { if (handle != INVALID_SOCKET) closesocket(handle); }
};

enum class Wait { ready, timeout, failed };

Wait waitSocket(SOCKET socket, bool write, std::chrono::milliseconds duration, bool connecting = false) {
    fd_set ready, errors;
    FD_ZERO(&ready);
    FD_ZERO(&errors);
    FD_SET(socket, &ready);
    FD_SET(socket, &errors);
    const timeval timeout{0, static_cast<long>(duration.count() * 1000)};
    const int count = select(0, write ? nullptr : &ready, write ? &ready : nullptr,
        connecting ? &errors : nullptr, &timeout);
    if (count == SOCKET_ERROR || (connecting && FD_ISSET(socket, &errors))) {
        return Wait::failed;
    }
    return count == 0 ? Wait::timeout : Wait::ready;
}

std::chrono::milliseconds pollUntil(Clock::time_point deadline) {
    return std::clamp(std::chrono::ceil<std::chrono::milliseconds>(deadline - Clock::now()), 0ms, pollInterval);
}

bool connectSocket(std::stop_token stop, SOCKET socket, const TcpClient::Settings& settings) {
    if (socket == INVALID_SOCKET) {
        return false;
    }
    u_long nonblocking = 1;
    const int noDelay = 1;
    if (ioctlsocket(socket, FIONBIO, &nonblocking) == SOCKET_ERROR
        || setsockopt(socket, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&noDelay), sizeof(noDelay))
            == SOCKET_ERROR) {
        return false;
    }

    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_port = htons(settings.port);
    if (InetPtonA(AF_INET, settings.address.c_str(), &address.sin_addr) != 1) {
        return false;
    }
    const auto deadline = Clock::now() + connectTimeout;
    if (connect(socket, reinterpret_cast<const sockaddr*>(&address), sizeof(address)) == 0) {
        return true;
    }
    if (WSAGetLastError() != WSAEWOULDBLOCK) {
        return false;
    }
    while (!stop.stop_requested() && Clock::now() < deadline) {
        switch (waitSocket(socket, true, pollUntil(deadline), true)) {
        case Wait::failed:
            return false;
        case Wait::ready: {
            int error = 0;
            int size = sizeof(error);
            return getsockopt(socket, SOL_SOCKET, SO_ERROR, reinterpret_cast<char*>(&error), &size) == 0
                && error == 0 && Clock::now() < deadline;
        }
        case Wait::timeout:
            break;
        }
    }
    return false;
}

bool sendFrame(SOCKET socket, std::uint64_t pcId, MessageType type, std::string_view body = {}) {
    if (body.size() > protocol::maxBodySize) {
        return false;
    }
    const auto header = protocol::encodeHeader({type, static_cast<std::uint32_t>(body.size()), pcId});
    if (!header) {
        return false;
    }
    std::string frame(header->begin(), header->end());
    frame.append(body);
    std::string_view remaining(frame);
    const auto deadline = Clock::now() + sendTimeout;
    // Finish an in-progress frame before sending GOODBYE on the same stream.
    while (!remaining.empty() && Clock::now() < deadline) {
        const int sent = send(socket, remaining.data(), static_cast<int>(remaining.size()), 0);
        if (sent > 0) {
            remaining.remove_prefix(sent);
        } else if (sent == 0 || WSAGetLastError() != WSAEWOULDBLOCK
            || waitSocket(socket, true, pollUntil(deadline)) == Wait::failed) {
            return false;
        }
    }
    return remaining.empty();
}

enum class Response { pending, registered, disconnected, invalid, authFailed, busy, badMetric, rejected };

class ResponseReader {
public:
    Response read(SOCKET socket, std::uint64_t pcId, bool registered) {
        for (;;) {
            const int received = recv(socket, buffer.data() + size, static_cast<int>(target - size), 0);
            if (received == SOCKET_ERROR && WSAGetLastError() == WSAEWOULDBLOCK) {
                return Response::pending;
            }
            if (received <= 0) {
                return Response::disconnected;
            }
            size += received;
            if (size != target) {
                continue;
            }

            if (target == protocol::headerSize) {
                const auto decoded = protocol::decodeHeader(
                    std::span<const char, protocol::headerSize>(buffer.data(), protocol::headerSize));
                if (decoded.status != protocol::HeaderStatus::valid) {
                    return Response::invalid;
                }
                const auto& header = decoded.header;
                if (!registered && header.type == MessageType::registerOk && header.pcId == pcId) {
                    reset();
                    return Response::registered;
                }
                if (header.type != MessageType::error || header.pcId != (registered ? pcId : 0)
                    || header.bodySize > buffer.size() - protocol::headerSize) {
                    return Response::invalid;
                }
                target = protocol::headerSize + header.bodySize;
                continue;
            }

            const auto error = PayloadSerialization::deserializeError(
                {buffer.data() + protocol::headerSize, size - protocol::headerSize});
            reset();
            if (!error) {
                return Response::invalid;
            }
            if (error->code == "AUTH_FAILED") {
                return Response::authFailed;
            }
            if (error->code == "BUSY") {
                return Response::busy;
            }
            if (registered && error->code == "BAD_METRIC"
                && error->forType == static_cast<std::uint8_t>(MessageType::metric)) {
                return Response::badMetric;
            }
            return Response::rejected;
        }
    }

private:
    void reset() {
        size = 0;
        target = protocol::headerSize;
    }

    std::array<char, protocol::headerSize + protocol::maxControlBodySize> buffer{};
    std::size_t size = 0;
    std::size_t target = protocol::headerSize;
};

Response awaitRegistration(std::stop_token stop, SOCKET socket, std::uint64_t pcId, ResponseReader& reader) {
    const auto deadline = Clock::now() + registerTimeout;
    while (!stop.stop_requested() && Clock::now() < deadline) {
        const auto ready = waitSocket(socket, false, pollUntil(deadline));
        if (ready == Wait::failed) {
            return Response::disconnected;
        }
        if (ready == Wait::ready && Clock::now() < deadline) {
            const auto response = reader.read(socket, pcId, false);
            if (response != Response::pending) {
                return response;
            }
        }
    }
    return Response::pending;
}

bool reportFailure(Response response) {
    // Log fixed messages only. The peer controls the error body.
    switch (response) {
    case Response::authFailed:
        std::cerr << "Agent TCP: AUTH_FAILED. Automatic reconnect stopped.\n";
        return false;
    case Response::busy:
        std::clog << "Agent TCP: BUSY.\n";
        break;
    case Response::invalid:
        std::clog << "Agent TCP: invalid server response.\n";
        break;
    case Response::rejected:
        std::clog << "Agent TCP: server rejected a frame.\n";
        break;
    case Response::pending:
        std::clog << "Agent TCP: registration response timed out.\n";
        break;
    default:
        std::clog << "Agent TCP: connection closed or I/O failed.\n";
        break;
    }
    return true;
}

template<typename T>
bool parseNumber(std::string_view value, T& result) {
    const auto end = value.data() + value.size();
    const auto [parsed, error] = std::from_chars(value.data(), end, result);
    return error == std::errc{} && parsed == end && result > 0;
}

} // namespace

std::optional<TcpClient::Settings> TcpClient::loadSettings(const char* path) {
    std::ifstream file(path, std::ios::binary);
    std::array<char, 1025> bytes{};
    if (!file || file.read(bytes.data(), bytes.size()) || !file.eof() || file.bad()) {
        return std::nullopt;
    }

    std::istringstream input(std::string(bytes.data(), static_cast<std::size_t>(file.gcount())));
    Settings settings;
    std::string port, id, token, extra;
    in_addr address{};
    if (!(input >> settings.address >> port >> id >> token) || (input >> extra)
        || settings.address.find('\0') != std::string::npos
        || InetPtonA(AF_INET, settings.address.c_str(), &address) != 1
        || !parseNumber(port, settings.port) || !parseNumber(id, settings.pcId)
        || !std::ranges::all_of(token, [](char ch) { return ch >= '!' && ch <= '~'; })) {
        return std::nullopt;
    }
    auto body = PayloadSerialization::serializeRegistrationToken(token);
    if (!body || !protocol::encodeHeader(
        {MessageType::registerAgent, static_cast<std::uint32_t>(body->size()), settings.pcId})) {
        return std::nullopt;
    }
    settings.registrationBody = std::move(*body);
    return settings;
}

TcpClient::TcpClient(Settings settings)
    : worker([this, settings = std::move(settings)](std::stop_token stop) { run(stop, settings); }) {}

void TcpClient::publishMetadata(const PcMetadata& snapshot) {
    auto next = std::make_shared<const PcMetadata>(snapshot);
    {
        const std::lock_guard lock(mutex);
        metadata.swap(next);
    }
    wake.notify_one();
}

void TcpClient::publishMetric(Metric sample) {
    auto next = std::make_unique<const Metric>(std::move(sample));
    const std::lock_guard lock(mutex);
    metric.swap(next);
}

void TcpClient::requestStop() {
    worker.request_stop();
}

void TcpClient::run(std::stop_token stop, const Settings& settings) {
    {
        std::unique_lock lock(mutex);
        if (!wake.wait(lock, stop, [this] { return metadata != nullptr; })) {
            return;
        }
    }
    const Winsock winsock;
    if (winsock.error != 0) {
        std::cerr << "Agent TCP: Winsock initialization failed.\n";
        return;
    }

    auto backoff = 1s;
    while (!stop.stop_requested() && runSession(stop, settings, backoff)) {
        if (stop.stop_requested()) {
            return;
        }
        std::clog << "Agent TCP: retrying in " << backoff.count() << "s.\n";
        std::unique_lock lock(mutex);
        wake.wait_for(lock, stop, backoff, [] { return false; });
        backoff = std::min(backoff * 2, maxBackoff);
    }
}

bool TcpClient::runSession(std::stop_token stop, const Settings& settings, std::chrono::seconds& backoff) {
    const Socket socket;
    const auto peer = socket.handle;
    const auto pcId = settings.pcId;
    if (!connectSocket(stop, peer, settings)) {
        if (!stop.stop_requested()) {
            std::clog << "Agent TCP: connection failed or timed out.\n";
        }
        return true;
    }
    if (stop.stop_requested()) {
        return false;
    }
    if (!sendFrame(peer, pcId, MessageType::registerAgent, settings.registrationBody)) {
        return reportFailure(Response::disconnected);
    }

    ResponseReader reader;
    const auto registration = awaitRegistration(stop, peer, pcId, reader);
    if (registration != Response::registered) {
        return !stop.stop_requested() && reportFailure(registration);
    }

    auto heartbeat = Clock::now() + heartbeatPeriod;
    std::shared_ptr<const PcMetadata> sentMetadata;
    while (!stop.stop_requested()) {
        const auto response = reader.read(peer, pcId, true);
        if (response == Response::badMetric) {
            std::clog << "Agent TCP: BAD_METRIC.\n";
        } else if (response != Response::pending) {
            return reportFailure(response);
        }

        std::shared_ptr<const PcMetadata> snapshot;
        {
            const std::lock_guard lock(mutex);
            snapshot = metadata;
        }
        if (snapshot != sentMetadata) {
            const auto body = PayloadSerialization::serializeMetadata(*snapshot);
            if (!body || body->size() > protocol::maxBodySize) {
                std::clog << "Agent TCP: Metadata cannot be encoded within the frame limit.\n";
                return true;
            }
            if (!sendFrame(peer, pcId, MessageType::metadata, *body)) {
                return reportFailure(Response::disconnected);
            }
            sentMetadata = std::move(snapshot);
        }
        if (stop.stop_requested()) {
            break;
        }
        if (Clock::now() >= heartbeat) {
            if (!sendFrame(peer, pcId, MessageType::heartbeat)) {
                return reportFailure(Response::disconnected);
            }
            heartbeat += heartbeatPeriod;
            backoff = 1s;
        }
        std::unique_ptr<const Metric> sample;
        {
            const std::lock_guard lock(mutex);
            sample = std::move(metric);
        }
        if (sample) {
            const auto body = PayloadSerialization::serializeMetric(*sample);
            if (!body || body->size() > protocol::maxBodySize) {
                std::clog << "Agent TCP: Metric cannot be encoded within the frame limit.\n";
            } else if (!sendFrame(peer, pcId, MessageType::metric, *body)) {
                return reportFailure(Response::disconnected);
            }
        }
        if (waitSocket(peer, false, pollInterval) == Wait::failed) {
            return reportFailure(Response::disconnected);
        }
    }

    if (sendFrame(peer, pcId, MessageType::goodbye)) {
        shutdown(peer, SD_SEND);
    }
    return false;
}
