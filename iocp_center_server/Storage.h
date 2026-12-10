#pragma once

#include "../Agent/Common/Metric.h"
#include "../Agent/Common/PcMetadata.h"

#include <array>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <iosfwd>
#include <mutex>
#include <optional>
#include <thread>
#include <variant>
#include <vector>

enum class PcState { online, offline };
enum class OfflineReason { disconnected, goodbye, heartbeatTimeout, initializationTimeout, rejected, shutdown };

class ConsoleDisplay;

struct SessionDiagnostic {
    std::uint64_t connectionId;
    std::uint32_t nativeError;
    std::array<char, 32> code{};
};

struct StorageRecord {
    std::uint64_t pcId;
    std::uint64_t generation;
    std::uint64_t receivedAtMs;
    std::variant<PcMetadata, Metric, PcState, SessionDiagnostic> data;
    OfflineReason offlineReason = OfflineReason::disconnected;
};

struct StorageLoss {
    std::uint64_t droppedMetrics = 0;
    std::uint64_t rejectedMetadata = 0;
    std::uint64_t rejectedRegistrations = 0;
    std::uint64_t droppedDiagnostics = 0;

    bool empty() const;
};

class StorageQueue {
public:
    explicit StorageQueue(std::size_t provisionedPcs);

    bool tryPush(StorageRecord record);
    bool tryOnline(std::uint64_t pcId, std::uint64_t generation, std::uint64_t now, bool replacing);
    void pushOffline(std::uint64_t pcId, std::uint64_t generation, std::uint64_t now, OfflineReason reason);
    void pushDiagnostic(StorageRecord record);
    void close();

    struct Work {
        std::optional<StorageRecord> record;
        StorageLoss loss;
    };
    std::optional<Work> waitPop();

    struct Usage {
        std::size_t used, capacity, dataUsed, dataCapacity;
    };
    Usage usage();

private:
    void pushLocked(StorageRecord record);

    static constexpr std::size_t dataLimit = 256;
    static constexpr std::size_t diagnosticLimit = 64;
    const std::size_t stateLimit;
    std::vector<std::optional<StorageRecord>> slots;
    std::size_t head = 0;
    std::size_t size = 0;
    std::size_t dataCount = 0;
    std::size_t diagnosticCount = 0;
    // Queued status events plus one reserved offline event for each active PC.
    std::size_t stateUsed = 0;
    StorageLoss loss;
    bool closed = false;
    std::mutex mutex;
    std::condition_variable ready;
};

class StorageWorker {
public:
    StorageWorker(StorageQueue& queue, std::ostream& output, std::ostream& diagnostics,
        ConsoleDisplay* display);
    ~StorageWorker();
    StorageWorker(const StorageWorker&) = delete;
    StorageWorker& operator=(const StorageWorker&) = delete;

    void start();
    bool stop();

private:
    void consume();

    StorageQueue& queue;
    std::ostream& output;
    std::ostream& diagnostics;
    ConsoleDisplay* const display;
    std::thread worker;
    std::uint64_t outputFailures = 0;
};
