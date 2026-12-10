#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>

#include "../Agent/Common/PacketProtocol.h"
#include "../Agent/Common/PayloadSerialization.h"
#include "ConsoleDisplay.h"
#include "Storage.h"
#include "Telemetry.h"

#include <algorithm>
#include <atomic>
#include <charconv>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <deque>
#include <fstream>
#include <iostream>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

namespace {

namespace protocol = PacketProtocol;
using Clock = std::chrono::steady_clock;

constexpr DWORD pollMilliseconds = 100;
constexpr ULONG bufferSize = 16 * 1024;
constexpr std::size_t maxSendBytes = 256 * 1024;
constexpr std::size_t maxSendFrames = 128;
constexpr auto errorDrainTimeout = std::chrono::seconds(2);
constexpr auto initializationTimeout = std::chrono::seconds(10);
constexpr auto metricErrorInterval = std::chrono::seconds(1);
constexpr auto heartbeatInterval = std::chrono::seconds(30);
constexpr auto heartbeatTimeout = 2 * heartbeatInterval;
constexpr auto defaultTimeoutCheckInterval = std::chrono::milliseconds(100);
constexpr std::size_t defaultMaxSessions = 1024;

std::atomic_bool stopping = false;

void requestStop() {
    stopping.store(true);
    stopping.notify_one();
}

std::uint64_t receivedEpochMillis() {
    const auto count = std::chrono::floor<std::chrono::milliseconds>(
        std::chrono::system_clock::now()).time_since_epoch().count();
    return count > 0 ? static_cast<std::uint64_t>(count) : 0;
}

using Credentials = std::unordered_map<std::uint64_t, std::string>;

Credentials loadCredentials(const char* path) {
    Credentials credentials;
    if (!path) {
        return credentials;
    }
    std::ifstream input(path);
    if (!input) {
        throw std::runtime_error("Cannot open the Agent credentials file");
    }

    for (std::string line; std::getline(input, line);) {
        const auto first = line.find_first_not_of(" \t\r");
        if (first == std::string::npos || line[first] == '#') {
            continue;
        }
        std::istringstream fields(line);
        std::string id, token, extra;
        std::uint64_t pcId = 0;
        fields >> id >> token;
        const auto end = id.data() + id.size();
        const auto [parsed, error] = std::from_chars(id.data(), end, pcId);
        const auto escapedSize = token.size() + std::count_if(token.begin(), token.end(),
            [](char byte) { return byte == '"' || byte == '\\'; });
        if (error != std::errc{} || parsed != end || pcId == 0 || token.empty() || escapedSize > 244
            || !std::all_of(token.begin(), token.end(), [](char byte) { return byte >= '!' && byte <= '~'; })
            || (fields >> extra) || !credentials.emplace(pcId, std::move(token)).second) {
            throw std::runtime_error("Invalid or duplicate entry in the Agent credentials file");
        }
    }
    if (!input.eof()) {
        throw std::runtime_error("Cannot read the Agent credentials file");
    }
    return credentials;
}

bool matchesToken(std::string_view expected, std::string_view supplied) {
    if (expected.size() != supplied.size()) {
        return false;
    }
    unsigned int difference = 0;
    for (std::size_t i = 0; i < expected.size(); ++i) {
        difference |= static_cast<unsigned char>(expected[i]) ^ static_cast<unsigned char>(supplied[i]);
    }
    return difference == 0;
}

enum class RegistrationState { awaitingRegister, awaitingMetadata, ready };

struct Session {
    Session(SOCKET acceptedSocket, std::atomic_size_t& liveSessions)
        : socket(acceptedSocket), liveSessions(liveSessions) {
        liveSessions.fetch_add(1, std::memory_order_relaxed);
    }

    ~Session() {
        if (socket != INVALID_SOCKET) {
            closesocket(socket);
        }
        liveSessions.fetch_sub(1, std::memory_order_relaxed);
    }

    // Called with the session lock held by either the worker or timeout thread.
    std::optional<OfflineReason> expiration(Clock::time_point now) const {
        if (phaseDeadline && now >= *phaseDeadline) {
            return OfflineReason::initializationTimeout;
        }
        if (!readingFinished && lastHeartbeat && now - *lastHeartbeat >= heartbeatTimeout) {
            return OfflineReason::heartbeatTimeout;
        }
        return std::nullopt;
    }

    std::mutex mutex;
    SOCKET socket = INVALID_SOCKET;
    std::vector<char> received;
    std::size_t expectedSize = protocol::headerSize;
    protocol::Header receivedHeader{};
    bool readingFinished = false;
    std::optional<Clock::time_point> phaseDeadline;
    std::optional<Clock::time_point> lastHeartbeat;
    RegistrationState registration = RegistrationState::awaitingRegister;
    std::uint64_t connectionId = 0;
    std::uint64_t pcId = 0;
    std::uint64_t generation = 0;
    Clock::time_point nextMetricError = Clock::time_point::min();

    std::deque<std::vector<char>> sendQueue;
    // These counts include the frame owned by the active send operation.
    std::size_t sendFrames = 0;
    std::size_t sendBytes = 0;

private:
    std::atomic_size_t& liveSessions;
};

class SessionManager {
public:
    using Connections = std::unordered_map<Session*, std::shared_ptr<Session>>;
    enum class Activation { accepted, busy, stopped };

    SessionManager(StorageQueue& storage, DisplayCounters* counters) : storage(storage), counters(counters) {}

    void add(const std::shared_ptr<Session>& session) {
        const std::lock_guard lock(mutex);
        connections.emplace(session.get(), session);
        publishCounts();
    }

    // Callers hold this session's lock. Activation changes the binding in
    // one step without waiting on the superseded session.
    Activation activate(Session& session, std::uint64_t pcId, std::uint64_t receivedAtMs) {
        const std::lock_guard lock(mutex);
        if (!connections.contains(&session)) {
            return Activation::stopped;
        }
        const auto [binding, inserted] = active.try_emplace(pcId, nullptr);
        if (!storage.tryOnline(pcId, nextGeneration, receivedAtMs, !inserted)) {
            if (inserted) {
                active.erase(binding);
            }
            return Activation::busy;
        }
        binding->second = &session;
        session.pcId = pcId;
        session.generation = nextGeneration++;
        publishCounts();
        return Activation::accepted;
    }

    bool superseded(const Session& session) {
        const std::lock_guard lock(mutex);
        return supersededLocked(session);
    }

    // The caller holds the session lock. Keep the binding check and commit
    // atomic with respect to duplicate registration.
    template<typename Commit>
    bool updateCurrent(Session& session, Commit commit) {
        const std::lock_guard lock(mutex);
        if (session.pcId == 0 || session.readingFinished || supersededLocked(session)) {
            return false;
        }
        commit();
        return true;
    }

    void deactivate(Session& session, OfflineReason reason) {
        const std::lock_guard lock(mutex);
        deactivateLocked(session, reason);
        publishCounts();
    }

    void remove(Session& session, OfflineReason reason) {
        const std::lock_guard lock(mutex);
        deactivateLocked(session, reason);
        connections.erase(&session);
        publishCounts();
    }

    Connections takeAll() {
        const std::lock_guard lock(mutex);
        const auto now = receivedEpochMillis();
        for (const auto& [pcId, session] : active) {
            storage.pushOffline(pcId, session->generation, now, OfflineReason::shutdown);
        }
        active.clear();
        auto closing = std::exchange(connections, {});
        publishCounts();
        return closing;
    }

    template<typename Close>
    void closeExpired(Clock::time_point now, Close closeSocket) {
        const std::lock_guard registryLock(mutex);
        for (auto entry = connections.begin(); entry != connections.end();) {
            const auto session = entry->second;
            // The normal lock order is Session, then SessionManager.
            // Maintenance skips any session whose lock is already held.
            const std::unique_lock lock(session->mutex, std::try_to_lock);
            if (lock) {
                const auto reason = session->expiration(now);
                if (reason || supersededLocked(*session)) {
                    closeSocket(*session);
                    deactivateLocked(*session, reason.value_or(OfflineReason::disconnected));
                    entry = connections.erase(entry);
                    publishCounts();
                    continue;
                }
            }
            ++entry;
        }
    }

private:
    bool supersededLocked(const Session& session) const {
        if (session.pcId == 0 || session.readingFinished) {
            return false;
        }
        const auto current = active.find(session.pcId);
        return current == active.end() || current->second != &session;
    }

    void deactivateLocked(Session& session, OfflineReason reason) {
        const auto current = active.find(session.pcId);
        if (current != active.end() && current->second == &session) {
            storage.pushOffline(session.pcId, session.generation, receivedEpochMillis(), reason);
            active.erase(current);
        }
    }

    void publishCounts() const {
        if (counters) {
            counters->connections.store(connections.size(), std::memory_order_relaxed);
            counters->authenticated.store(active.size(), std::memory_order_relaxed);
        }
    }

    std::mutex mutex;
    Connections connections;
    std::unordered_map<std::uint64_t, Session*> active;
    StorageQueue& storage;
    DisplayCounters* const counters;
    std::uint64_t nextGeneration = 1;
};

enum class OperationKind { start, receive, send };

struct SendProgress {
    DWORD size = 0;
    DWORD offset = 0;

    constexpr DWORD remaining() const { return size - offset; }

    constexpr bool advance(DWORD transferred) {
        if (transferred == 0 || transferred > remaining()) {
            return false;
        }
        offset += transferred;
        return true;
    }
};

// A short completion advances only by the reported bytes. A zero-byte or
// oversized completion must leave the remaining range intact.
static_assert([] {
    SendProgress progress{16};
    return progress.advance(5) && progress.offset == 5 && progress.remaining() == 11
        && !progress.advance(0) && !progress.advance(12) && progress.remaining() == 11
        && progress.advance(11) && progress.remaining() == 0;
}());

struct IoOperation : OVERLAPPED {
    explicit IoOperation(std::shared_ptr<Session> owner)
        : OVERLAPPED{}, session(std::move(owner)) {}

    // The completion owns this operation. The operation keeps its session
    // alive. Session never owns an IoOperation.
    std::shared_ptr<Session> session;
    OperationKind kind = OperationKind::start;
    std::vector<char> bytes;
    WSABUF buffer{};
    DWORD receiveFlags = 0;
    SendProgress send;
};

[[noreturn]] void fail(const char* operation, int error) {
    throw std::system_error(error, std::system_category(), operation);
}

class IocpServer {
public:
    IocpServer(Credentials credentials, StorageQueue& storage, std::size_t maxSessions,
        DisplayCounters* counters, std::ostream& diagnostics)
        : credentials(std::move(credentials)), storage(storage), maxSessions(maxSessions),
          counters(counters), diagnostics(diagnostics), sessions(storage, counters) {}
    ~IocpServer() { stop(); }

    int acceptFailure() const {
        return selectError.load();
    }

    unsigned short start(const char* bindAddress, unsigned short port, bool frameEcho,
        std::chrono::milliseconds timeoutCheckInterval) {
        echoFrames = frameEcho;
        WSADATA data{};
        if (const int error = WSAStartup(MAKEWORD(2, 2), &data); error != 0) {
            fail("WSAStartup", error);
        }
        winsockStarted = true;

        completionPort = CreateIoCompletionPort(INVALID_HANDLE_VALUE, nullptr, 0, 0);
        if (!completionPort) {
            fail("CreateIoCompletionPort", GetLastError());
        }

        sockaddr_in address{};
        address.sin_family = AF_INET;
        address.sin_port = htons(port);
        if (InetPtonA(AF_INET, bindAddress, &address.sin_addr) != 1) {
            throw std::invalid_argument("Expected an IPv4 bind address");
        }

        listener = WSASocketW(AF_INET, SOCK_STREAM, IPPROTO_TCP, nullptr, 0, WSA_FLAG_OVERLAPPED);
        if (listener == INVALID_SOCKET) {
            fail("WSASocket", WSAGetLastError());
        }
        if (bind(listener, reinterpret_cast<const sockaddr*>(&address), sizeof(address)) != 0
            || listen(listener, SOMAXCONN) != 0) {
            fail("bind/listen", WSAGetLastError());
        }
        u_long nonblocking = 1;
        if (ioctlsocket(listener, FIONBIO, &nonblocking) != 0) {
            fail("ioctlsocket", WSAGetLastError());
        }
        int addressSize = sizeof(address);
        if (getsockname(listener, reinterpret_cast<sockaddr*>(&address), &addressSize) != 0) {
            fail("getsockname", WSAGetLastError());
        }

        const auto workerCount = std::clamp(std::thread::hardware_concurrency(), 2u, 8u);
        workers.reserve(workerCount);
        for (unsigned int i = 0; i < workerCount; ++i) {
            workers.emplace_back([this](std::stop_token stop) { work(stop); });
        }
        acceptThread = std::jthread([this](std::stop_token stop) { acceptConnections(stop); });
        timeoutThread = std::jthread([this, timeoutCheckInterval](std::stop_token stop) {
            checkSessionTimeouts(stop, timeoutCheckInterval);
        });
        return ntohs(address.sin_port);
    }

    void stop() {
        timeoutThread.request_stop();
        if (acceptThread.joinable()) {
            acceptThread.request_stop();
            acceptThread.join();
        }
        if (timeoutThread.joinable()) {
            timeoutThread.join();
        }
        if (listener != INVALID_SOCKET) {
            closesocket(listener);
            listener = INVALID_SOCKET;
        }

        auto closing = sessions.takeAll();
        for (const auto& entry : closing) {
            const auto& session = entry.second;
            const std::lock_guard lock(session->mutex);
            closeSession(*session);
        }
        closing.clear();

        for (auto count = pending.load(); count != 0; count = pending.load()) {
            pending.wait(count);
        }
        for (auto& worker : workers) {
            worker.request_stop();
        }
        workers.clear();
        if (completionPort) {
            CloseHandle(completionPort);
            completionPort = nullptr;
        }
        if (winsockStarted) {
            WSACleanup();
            winsockStarted = false;
        }
    }

private:
    void checkSessionTimeouts(std::stop_token stop, std::chrono::milliseconds interval) {
        std::mutex waitMutex;
        std::condition_variable_any wake;
        std::unique_lock lock(waitMutex);
        while (!stop.stop_requested()) {
            sessions.closeExpired(Clock::now(), [this](Session& session) { closeSocket(session); });
            wake.wait_for(lock, stop, interval, [] { return false; });
        }
    }

    void acceptConnections(std::stop_token stop) {
        while (!stop.stop_requested()) {
            fd_set readable;
            FD_ZERO(&readable);
            FD_SET(listener, &readable);
            const timeval interval{0, pollMilliseconds * 1000};
            const int ready = select(0, &readable, nullptr, nullptr, &interval);
            if (ready == SOCKET_ERROR) {
                const int error = WSAGetLastError();
                if (error == WSAEINTR) {
                    continue;
                }
                if (!stop.stop_requested()) {
                    selectError.store(error);
                    requestStop();
                }
                return;
            }
            if (ready == 0 || stop.stop_requested()) {
                continue;
            }

            try {
                acceptConnection();
            } catch (const std::exception& error) {
                diagnostics << "Accept setup failed: " << error.what() << '\n' << std::flush;
            }
        }
    }

    void acceptConnection() {
        const SOCKET acceptedSocket = accept(listener, nullptr, nullptr);
        if (acceptedSocket == INVALID_SOCKET) {
            const int error = WSAGetLastError();
            if (error != WSAEWOULDBLOCK && error != WSAECONNRESET) {
                fail("accept", error);
            }
            return;
        }
        // Only the accept thread admits sessions. A closing session keeps its
        // slot until its last outstanding I/O releases it.
        if (liveSessions.load(std::memory_order_relaxed) >= maxSessions) {
            closesocket(acceptedSocket);
            return;
        }
        std::shared_ptr<Session> session;
        try {
            session = std::make_shared<Session>(acceptedSocket, liveSessions);
        } catch (...) {
            closesocket(acceptedSocket);
            throw;
        }
        if (!echoFrames) {
            session->phaseDeadline = Clock::now() + initializationTimeout;
        }
        session->connectionId = nextConnectionId++;
        if (!CreateIoCompletionPort(reinterpret_cast<HANDLE>(session->socket), completionPort, 0, 0)) {
            fail("Associate accepted socket", GetLastError());
        }
        auto operation = std::make_unique<IoOperation>(session);
        operation->bytes.resize(bufferSize);
        sessions.add(session);
        ++pending;
        auto* posted = operation.release();
        if (!PostQueuedCompletionStatus(completionPort, 0, 0, posted)) {
            const auto error = GetLastError();
            operation.reset(posted);
            completeOne();
            const std::lock_guard lock(session->mutex);
            closeSession(*session);
            fail("PostQueuedCompletionStatus", error);
        }
    }

    void work(std::stop_token stop) {
        while (!stop.stop_requested()) {
            DWORD transferred = 0;
            ULONG_PTR key = 0;
            OVERLAPPED* completed = nullptr;
            const BOOL success = GetQueuedCompletionStatus(
                completionPort, &transferred, &key, &completed, pollMilliseconds);
            const DWORD error = success ? ERROR_SUCCESS : GetLastError();
            if (!completed) {
                continue;
            }
            handleCompletion(std::unique_ptr<IoOperation>(static_cast<IoOperation*>(completed)),
                error, transferred);
            completeOne();
        }
    }

    void handleCompletion(std::unique_ptr<IoOperation> operation, DWORD error, DWORD transferred) {
        const auto session = operation->session;
        const std::lock_guard lock(session->mutex);
        if (session->socket == INVALID_SOCKET) {
            return;
        }
        if (error != ERROR_SUCCESS) {
            reportSessionError(*session, "IO_COMPLETION", error);
            closeSession(*session);
            return;
        }
        const auto expiration = session->expiration(Clock::now());
        if (expiration || sessions.superseded(*session)) {
            closeSession(*session, expiration.value_or(OfflineReason::disconnected));
            return;
        }

        try {
            switch (operation->kind) {
            case OperationKind::start:
                submit(*session, std::move(operation), OperationKind::receive);
                break;
            case OperationKind::receive:
                if (transferred == 0) {
                    finishReading(*session);
                    break;
                }
                receiveFrames(session, std::span<const char>{operation->bytes.data(), transferred});
                if (!session->readingFinished && session->socket != INVALID_SOCKET) {
                    submit(*session, std::move(operation), OperationKind::receive);
                }
                break;
            case OperationKind::send:
                if (!operation->send.advance(transferred)) {
                    reportSessionError(*session, "INVALID_SEND_COMPLETION");
                    closeSession(*session);
                    break;
                }
                if (operation->send.remaining() != 0) {
                    submit(*session, std::move(operation), OperationKind::send);
                    break;
                }
                session->sendBytes -= operation->bytes.size();
                --session->sendFrames;
                if (!session->sendQueue.empty()) {
                    startSend(*session, std::move(operation));
                } else if (session->readingFinished) {
                    closeSession(*session);
                }
                break;
            }
        } catch (const std::exception&) {
            reportSessionError(*session, "SESSION_EXCEPTION");
            closeSession(*session);
        }
    }

    void receiveFrames(const std::shared_ptr<Session>& owner, std::span<const char> input) {
        auto& session = *owner;
        while (!input.empty()) {
            if (session.pcId != 0 && sessions.superseded(session)) {
                closeSession(session);
                return;
            }
            const auto count = std::min(input.size(), session.expectedSize - session.received.size());
            const auto part = input.first(count);
            session.received.insert(session.received.end(), part.begin(), part.end());
            input = input.subspan(count);
            if (session.received.size() != session.expectedSize) {
                return;
            }

            if (session.expectedSize == protocol::headerSize) {
                const auto decoded = protocol::decodeHeader(
                    std::span<const char, protocol::headerSize>{session.received.data(), protocol::headerSize});
                if (decoded.status == protocol::HeaderStatus::invalid) {
                    increment(&DisplayCounters::protocolErrors);
                    reportSessionError(session, "INVALID_HEADER");
                    closeSession(session);
                    return;
                }
                if (decoded.status == protocol::HeaderStatus::unknownType
                    || !protocol::isAgentMessage(decoded.header.type)) {
                    sendError(owner, "BAD_TYPE", decoded.header.type);
                    return;
                }
                if (!echoFrames) {
                    const auto error = sessionHeaderError(session, decoded.header);
                    if (!error.empty()) {
                        sendError(owner, error, decoded.header.type);
                        return;
                    }
                }
                session.receivedHeader = decoded.header;
                session.expectedSize = protocol::headerSize + decoded.header.bodySize;
                if (decoded.header.bodySize != 0) {
                    session.received.reserve(session.expectedSize);
                    continue;
                }
            }

            if (!echoFrames) {
                const auto now = Clock::now();
                if (const auto expiration = session.expiration(now)) {
                    closeSession(session, *expiration);
                    return;
                }
                handleFrame(owner, now, receivedEpochMillis());
            } else if (session.receivedHeader.type == protocol::MessageType::metadata
                || session.receivedHeader.type == protocol::MessageType::metric) {
                enqueueSend(owner, std::move(session.received));
            }
            if (session.readingFinished || session.socket == INVALID_SOCKET) {
                return;
            }
            session.received.clear();
            session.expectedSize = protocol::headerSize;
        }
    }

    static std::string_view sessionHeaderError(const Session& session, const protocol::Header& header) {
        using enum protocol::MessageType;
        if (session.registration == RegistrationState::awaitingRegister) {
            return header.type == registerAgent ? "" : "BAD_STATE";
        }
        if (header.pcId != session.pcId) {
            return "ID_MISMATCH";
        }
        if (header.type == registerAgent || (session.registration == RegistrationState::awaitingMetadata
            && header.type != metadata && header.type != goodbye)) {
            return "BAD_STATE";
        }
        return "";
    }

    void handleFrame(const std::shared_ptr<Session>& owner, Clock::time_point now, std::uint64_t receivedAtMs) {
        auto& session = *owner;
        const auto header = session.receivedHeader;
        const std::string_view body{session.received.data() + protocol::headerSize, header.bodySize};
        using enum protocol::MessageType;
        switch (header.type) {
        case registerAgent: {
            const auto token = PayloadSerialization::deserializeRegistrationToken(body);
            const auto entry = credentials.find(header.pcId);
            if (!token || entry == credentials.end() || !matchesToken(entry->second, *token)) {
                sendError(owner, "AUTH_FAILED", header.type);
                return;
            }
            const auto reply = protocol::encodeHeader({registerOk, 0, header.pcId});
            std::vector<char> frame(reply->begin(), reply->end());
            const auto activation = sessions.activate(session, header.pcId, receivedAtMs);
            if (activation == SessionManager::Activation::busy) {
                sendError(owner, "BUSY", header.type);
                return;
            }
            if (activation == SessionManager::Activation::stopped) {
                closeSession(session);
                return;
            }
            session.registration = RegistrationState::awaitingMetadata;
            const auto registeredAt = Clock::now();
            session.phaseDeadline = registeredAt + initializationTimeout;
            session.lastHeartbeat = registeredAt; // Baseline until the first valid Heartbeat.
            enqueueSend(owner, std::move(frame));
            break;
        }
        case metadata: {
            increment(&DisplayCounters::metadata);
            auto snapshot = Telemetry::readMetadata(body, receivedAtMs);
            if (!snapshot) {
                sendError(owner, "BAD_METADATA", header.type);
                return;
            }
            bool accepted = false;
            if (!sessions.updateCurrent(session, [&] {
                accepted = storage.tryPush({session.pcId, session.generation, snapshot->receivedAtMs,
                    std::move(snapshot->payload)});
                if (accepted) {
                    session.registration = RegistrationState::ready;
                    session.phaseDeadline.reset();
                }
            })) {
                closeSession(session);
            } else if (!accepted) {
                sendError(owner, "BUSY", header.type);
            }
            break;
        }
        case metric: {
            increment(&DisplayCounters::metrics);
            auto sample = Telemetry::readMetric(body, receivedAtMs);
            if (!sample) {
                increment(&DisplayCounters::invalidMetrics);
                if (now >= session.nextMetricError) {
                    session.nextMetricError = now + metricErrorInterval;
                    sendError(owner, "BAD_METRIC", header.type, false);
                }
                return;
            }
            if (!sessions.updateCurrent(session, [&] {
                const bool accepted = storage.tryPush({session.pcId, session.generation, sample->receivedAtMs,
                    std::move(sample->payload)});
                increment(accepted ? &DisplayCounters::acceptedMetrics : &DisplayCounters::droppedMetrics);
            })) {
                closeSession(session);
            }
            break;
        }
        case heartbeat:
            increment(&DisplayCounters::heartbeats);
            if (!sessions.updateCurrent(session, [&] { session.lastHeartbeat = now; })) {
                closeSession(session);
            }
            break;
        case goodbye:
            finishReading(session, OfflineReason::goodbye);
            break;
        default:
            break;
        }
    }

    void sendError(const std::shared_ptr<Session>& owner, std::string_view code, protocol::MessageType type,
        bool closeAfterSend = true) {
        auto& session = *owner;
        if (code != "BUSY" && code != "BAD_METRIC") {
            increment(&DisplayCounters::protocolErrors);
        }
        reportSessionError(session, code);
        std::string body = "{\"code\":\"";
        body += code;
        body += "\",\"for_type\":" + std::to_string(static_cast<unsigned int>(type)) + "}";
        const auto header = protocol::encodeHeader({
            protocol::MessageType::error, static_cast<std::uint32_t>(body.size()), session.pcId});
        std::vector<char> frame(header->begin(), header->end());
        frame.insert(frame.end(), body.begin(), body.end());
        if (closeAfterSend) {
            sessions.deactivate(session, OfflineReason::rejected);
            session.readingFinished = true;
            session.phaseDeadline = Clock::now() + errorDrainTimeout;
        } else if (!hasSendCapacity(session, frame.size())) {
            return;
        }
        enqueueSend(owner, std::move(frame));
    }

    void finishReading(Session& session, OfflineReason reason = OfflineReason::disconnected) {
        session.readingFinished = true;
        sessions.deactivate(session, reason);
        if (session.sendFrames == 0) {
            closeSession(session);
        } else {
            session.phaseDeadline = Clock::now() + errorDrainTimeout;
        }
    }

    void reportSessionError(const Session& session, std::string_view code, std::uint32_t nativeError = 0) {
        SessionDiagnostic diagnostic{session.connectionId, nativeError};
        std::copy_n(code.begin(), std::min(code.size(), diagnostic.code.size() - 1), diagnostic.code.begin());
        storage.pushDiagnostic({session.pcId, session.generation, receivedEpochMillis(), diagnostic});
    }

    static bool hasSendCapacity(const Session& session, std::size_t size) {
        return session.sendFrames < maxSendFrames && size <= maxSendBytes - session.sendBytes;
    }

    void enqueueSend(const std::shared_ptr<Session>& owner, std::vector<char> frame) {
        auto& session = *owner;
        if (!hasSendCapacity(session, frame.size())) {
            closeSession(session);
            return;
        }
        const auto size = frame.size();
        session.sendQueue.push_back(std::move(frame));
        session.sendBytes += size;
        if (session.sendFrames++ == 0) {
            startSend(session, std::make_unique<IoOperation>(owner));
        }
    }

    void startSend(Session& session, std::unique_ptr<IoOperation> operation) {
        operation->bytes = std::move(session.sendQueue.front());
        session.sendQueue.pop_front();
        operation->send = SendProgress{static_cast<DWORD>(operation->bytes.size())};
        submit(session, std::move(operation), OperationKind::send);
    }

    // Called under the session lock, which also serializes socket closure.
    void submit(Session& session, std::unique_ptr<IoOperation> operation, OperationKind kind) {
        static_cast<OVERLAPPED&>(*operation) = {};
        operation->kind = kind;
        ++pending;
        auto* posted = operation.release();
        int result;
        if (kind == OperationKind::receive) {
            posted->buffer = {bufferSize, posted->bytes.data()};
            posted->receiveFlags = 0;
            result = WSARecv(session.socket, &posted->buffer, 1, nullptr, &posted->receiveFlags, posted, nullptr);
        } else {
            posted->buffer = {posted->send.remaining(), posted->bytes.data() + posted->send.offset};
            result = WSASend(session.socket, &posted->buffer, 1, nullptr, 0, posted, nullptr);
        }
        const int error = result == SOCKET_ERROR ? WSAGetLastError() : 0;
        if (error != 0 && error != WSA_IO_PENDING) {
            operation.reset(posted);
            completeOne();
            reportSessionError(session, "IO_SUBMIT", static_cast<std::uint32_t>(error));
            closeSession(session);
        }
    }

    void closeSession(Session& session, OfflineReason reason = OfflineReason::disconnected) {
        if (session.socket != INVALID_SOCKET) {
            closeSocket(session);
            sessions.remove(session, reason);
        }
    }

    void closeSocket(Session& session) {
        closesocket(session.socket);
        session.socket = INVALID_SOCKET;
        session.sendQueue.clear();
    }

    void completeOne() {
        if (pending.fetch_sub(1) == 1) {
            pending.notify_all();
        }
    }

    void increment(std::atomic_uint64_t DisplayCounters::* counter) {
        if (counters) {
            (counters->*counter).fetch_add(1, std::memory_order_relaxed);
        }
    }

    bool winsockStarted = false;
    bool echoFrames = false;
    HANDLE completionPort = nullptr;
    SOCKET listener = INVALID_SOCKET;
    std::vector<std::jthread> workers;
    std::jthread acceptThread;
    std::jthread timeoutThread;
    std::uint64_t nextConnectionId = 1;
    const Credentials credentials;
    StorageQueue& storage;
    const std::size_t maxSessions;
    DisplayCounters* const counters;
    std::ostream& diagnostics;
    std::atomic_size_t liveSessions = 0;
    SessionManager sessions;
    std::atomic_size_t pending = 0;
    std::atomic_int selectError = 0;
};

BOOL WINAPI handleConsoleControl(DWORD event) {
    if (event == CTRL_C_EVENT || event == CTRL_BREAK_EVENT) {
        requestStop();
        return TRUE;
    }
    return FALSE;
}

void waitForStop(bool stopOnInput) {
    if (!stopOnInput) {
        stopping.wait(false);
        return;
    }

    std::jthread inputThread([](std::stop_token stop) {
        const HANDLE input = GetStdHandle(STD_INPUT_HANDLE);
        while (!stop.stop_requested()) {
            char bytes[128];
            DWORD read = 0;
            if (!ReadFile(input, bytes, sizeof(bytes), &read, nullptr) || read == 0
                || std::find(bytes, bytes + read, '\n') != bytes + read) {
                requestStop();
                return;
            }
        }
    });
    stopping.wait(false);
    inputThread.request_stop();
    const HANDLE thread = inputThread.native_handle();
    while (WaitForSingleObject(thread, 0) == WAIT_TIMEOUT) {
        // If cancellation precedes ReadFile, try again until the reader exits.
        CancelSynchronousIo(thread);
        WaitForSingleObject(thread, pollMilliseconds);
    }
    inputThread.join();
}

} // namespace

int main(int argc, char* argv[]) {
    std::cin.tie(nullptr);
    std::cerr.tie(nullptr);
    unsigned short port = 9000;
    const char* address = "127.0.0.1";
    const char* credentialsPath = nullptr;
    auto timeoutCheckInterval = defaultTimeoutCheckInterval;
    auto maxSessions = defaultMaxSessions;
    bool stopOnInput = false;
    bool frameEcho = false;
    bool displayRequested = false;
    bool timeoutCheckConfigured = false;
    bool maxSessionsConfigured = false;
    int positionalCount = argc - 1;
    while (positionalCount > 0) {
        const std::string_view flag = argv[positionalCount];
        if (flag == "--stop-on-stdin" && !stopOnInput) {
            stopOnInput = true;
        } else if (flag == "--display" && !displayRequested) {
            displayRequested = true;
        } else if (flag == "--frame-echo" && !frameEcho) {
            frameEcho = true;
        } else if (flag.starts_with("--agents=") && flag.size() > 9 && !credentialsPath) {
            credentialsPath = argv[positionalCount] + 9;
        } else if (constexpr std::string_view prefix = "--timeout-check-ms=";
            flag.starts_with(prefix) && !timeoutCheckConfigured) {
            const auto input = flag.substr(prefix.size());
            std::uint32_t milliseconds = 0;
            const auto end = input.data() + input.size();
            const auto [parsed, error] = std::from_chars(input.data(), end, milliseconds);
            if (error != std::errc{} || parsed != end || milliseconds == 0) {
                std::cerr << "Timeout check interval must be a positive number of milliseconds.\n";
                return EXIT_FAILURE;
            }
            timeoutCheckInterval = std::chrono::milliseconds(milliseconds);
            timeoutCheckConfigured = true;
        } else if (constexpr std::string_view maxSessionsPrefix = "--max-sessions=";
            flag.starts_with(maxSessionsPrefix) && !maxSessionsConfigured) {
            const auto input = flag.substr(maxSessionsPrefix.size());
            const auto end = input.data() + input.size();
            const auto [parsed, error] = std::from_chars(input.data(), end, maxSessions);
            if (error != std::errc{} || parsed != end || maxSessions == 0) {
                std::cerr << "Maximum sessions must be a positive integer.\n";
                return EXIT_FAILURE;
            }
            maxSessionsConfigured = true;
        } else {
            break;
        }
        --positionalCount;
    }
    if (positionalCount > 2) {
        std::cerr << "Usage: IocpCenterServer [port] [IPv4 address] [--agents=<file>] "
            "[--timeout-check-ms=<ms>] [--max-sessions=<count>] [--stop-on-stdin] [--frame-echo] [--display]\n";
        return EXIT_FAILURE;
    }
    if (positionalCount >= 1) {
        const std::string_view input = argv[1];
        const auto end = input.data() + input.size();
        const auto [parsed, error] = std::from_chars(input.data(), end, port);
        if (error != std::errc{} || parsed != end) {
            std::cerr << "Port must be between 0 and 65535.\n";
            return EXIT_FAILURE;
        }
    }
    if (positionalCount == 2) {
        address = argv[2];
    }
    if (frameEcho && (std::string_view(address) != "127.0.0.1" || credentialsPath)) {
        std::cerr << "Frame echo requires a loopback bind and no credentials file.\n";
        return EXIT_FAILURE;
    }

    try {
        if (!stopOnInput && !SetConsoleCtrlHandler(handleConsoleControl, TRUE)) {
            fail("SetConsoleCtrlHandler", GetLastError());
        }
        auto credentials = loadCredentials(credentialsPath);
        StorageQueue storage(credentials.size());
        std::ofstream displayLog, displayDiagnostics;
        ConsoleDisplay display(displayRequested);
        if (display.available()) {
            const auto logBase = "IocpCenterServer-display-" + std::to_string(GetCurrentProcessId());
            displayLog.open(logBase + ".log", std::ios::app);
            displayDiagnostics.open(logBase + ".err.log", std::ios::app);
        }
        const bool useDisplay = display.available() && displayLog.is_open() && displayDiagnostics.is_open();
        std::ostream& output = useDisplay ? displayLog : std::cout;
        std::ostream& diagnostics = useDisplay ? displayDiagnostics : std::cerr;
        StorageWorker storageWorker(storage, output, diagnostics, useDisplay ? &display : nullptr);
        IocpServer server{std::move(credentials), storage, maxSessions,
            useDisplay ? &display.counters : nullptr, diagnostics};
        port = server.start(address, port, frameEcho, timeoutCheckInterval);
        output << "Listening on " << address << ':' << port << std::endl;
        if (useDisplay) {
            display.start(storage, address, port, !stopOnInput);
        }
        storageWorker.start();
        waitForStop(stopOnInput);
        server.stop();
        const bool storageStopped = storageWorker.stop();
        if (const int error = server.acceptFailure(); error != 0) {
            fail("select", error);
        }
        if (!storageStopped) {
            return EXIT_FAILURE;
        }
        output << "Stopped\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return EXIT_FAILURE;
    }
    return EXIT_SUCCESS;
}
