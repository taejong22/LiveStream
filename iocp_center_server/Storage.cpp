#include "Storage.h"
#include "ConsoleDisplay.h"
#include "../Agent/Common/PayloadSerialization.h"

#include <cassert>
#include <iostream>
#include <utility>

bool StorageLoss::empty() const {
    return droppedMetrics == 0 && rejectedMetadata == 0 && rejectedRegistrations == 0 && droppedDiagnostics == 0;
}

StorageQueue::StorageQueue(std::size_t provisionedPcs)
    : stateLimit(2 * provisionedPcs + 256), slots(dataLimit + stateLimit + diagnosticLimit) {}

bool StorageQueue::tryPush(StorageRecord record) {
    assert(std::holds_alternative<Metric>(record.data) || std::holds_alternative<PcMetadata>(record.data));
    const std::lock_guard lock(mutex);
    if (closed || dataCount == dataLimit) {
        if (std::holds_alternative<Metric>(record.data)) {
            ++loss.droppedMetrics;
        } else {
            ++loss.rejectedMetadata;
        }
        ready.notify_one();
        return false;
    }
    ++dataCount;
    pushLocked(std::move(record));
    return true;
}

bool StorageQueue::tryOnline(std::uint64_t pcId, std::uint64_t generation, std::uint64_t now, bool replacing) {
    const std::lock_guard lock(mutex);
    const std::size_t required = replacing ? 1 : 2;
    if (closed || stateLimit - stateUsed < required) {
        ++loss.rejectedRegistrations;
        ready.notify_one();
        return false;
    }
    stateUsed += required;
    pushLocked({pcId, generation, now, PcState::online});
    return true;
}

void StorageQueue::pushOffline(std::uint64_t pcId, std::uint64_t generation, std::uint64_t now,
    OfflineReason reason) {
    const std::lock_guard lock(mutex);
    assert(!closed);
    // Convert the reservation to a queued event without consuming another slot.
    pushLocked({pcId, generation, now, PcState::offline, reason});
}

void StorageQueue::pushDiagnostic(StorageRecord record) {
    assert(std::holds_alternative<SessionDiagnostic>(record.data));
    const std::lock_guard lock(mutex);
    if (closed || diagnosticCount == diagnosticLimit) {
        ++loss.droppedDiagnostics;
        ready.notify_one();
        return;
    }
    ++diagnosticCount;
    pushLocked(std::move(record));
}

void StorageQueue::pushLocked(StorageRecord record) {
    assert(size < slots.size());
    slots[(head + size) % slots.size()].emplace(std::move(record));
    ++size;
    ready.notify_one();
}

void StorageQueue::close() {
    const std::lock_guard lock(mutex);
    closed = true;
    ready.notify_one();
}

StorageQueue::Usage StorageQueue::usage() {
    const std::lock_guard lock(mutex);
    return {size, slots.size(), dataCount, dataLimit};
}

std::optional<StorageQueue::Work> StorageQueue::waitPop() {
    std::unique_lock lock(mutex);
    ready.wait(lock, [this] { return size != 0 || !loss.empty() || closed; });
    if (size == 0 && loss.empty()) {
        return std::nullopt;
    }
    Work work{std::nullopt, std::exchange(loss, {})};
    if (size != 0) {
        work.record.swap(slots[head]);
        head = (head + 1) % slots.size();
        --size;
        if (std::holds_alternative<PcState>(work.record->data)) {
            --stateUsed;
        } else if (std::holds_alternative<SessionDiagnostic>(work.record->data)) {
            --diagnosticCount;
        } else {
            --dataCount;
        }
    }
    return work;
}

namespace {

// The consumer owns this record. Replace this function's destination to add
// persistence while preserving the queue and the network-side admission rules.
bool writeRecord(std::ostream& output, const StorageRecord& record) {
    if (const auto* diagnostic = std::get_if<SessionDiagnostic>(&record.data)) {
        output << "{\"type\":\"session_error\",\"connection_id\":" << diagnostic->connectionId
            << ",\"pc_id\":" << record.pcId << ",\"generation\":" << record.generation
            << ",\"received_at_ms\":" << record.receivedAtMs << ",\"code\":\"" << diagnostic->code.data()
            << "\",\"native_error\":" << diagnostic->nativeError << "}\n" << std::flush;
        return output.good();
    }
    if (const auto* state = std::get_if<PcState>(&record.data)) {
        output << "{\"type\":\"pc_status\",\"pc_id\":" << record.pcId
            << ",\"generation\":" << record.generation
            << ",\"received_at_ms\":" << record.receivedAtMs
            << ",\"online\":" << (*state == PcState::online ? "true" : "false") << "}\n" << std::flush;
        return output.good();
    }

    const auto* metric = std::get_if<Metric>(&record.data);
    const auto payload = metric ? PayloadSerialization::serializeMetric(*metric)
        : PayloadSerialization::serializeMetadata(std::get<PcMetadata>(record.data));
    if (!payload) {
        return false;
    }
    output << "{\"type\":\"" << (metric ? "metric" : "metadata") << "\",\"pc_id\":" << record.pcId
        << ",\"generation\":" << record.generation << ",\"received_at_ms\":" << record.receivedAtMs;
    if (metric) {
        output << ",\"measured_at_ms\":" << metric->timestamp.value();
    }
    output << ",\"payload\":" << *payload << "}\n" << std::flush;
    return output.good();
}

bool reportLoss(std::ostream& output, const StorageLoss& loss) {
    output << "{\"type\":\"storage_overflow\",\"dropped_metrics\":" << loss.droppedMetrics
        << ",\"rejected_metadata\":" << loss.rejectedMetadata
        << ",\"rejected_registrations\":" << loss.rejectedRegistrations
        << ",\"dropped_diagnostics\":" << loss.droppedDiagnostics << "}\n" << std::flush;
    return output.good();
}

} // namespace

StorageWorker::StorageWorker(StorageQueue& queue, std::ostream& output, std::ostream& diagnostics,
    ConsoleDisplay* display)
    : queue(queue), output(output), diagnostics(diagnostics), display(display) {}

StorageWorker::~StorageWorker() {
    stop();
}

void StorageWorker::start() {
    worker = std::thread([this] { consume(); });
}

bool StorageWorker::stop() {
    if (worker.joinable()) {
        queue.close();
        worker.join();
        if (outputFailures != 0) {
            diagnostics << "Failed console writes for storage records or loss reports: " << outputFailures << '\n';
        }
    }
    return outputFailures == 0;
}

void StorageWorker::consume() {
    while (auto work = queue.waitPop()) {
        if (!work->loss.empty() && !reportLoss(output, work->loss)) {
            ++outputFailures;
        }
        if (work->record) {
            try {
                if (!writeRecord(output, *work->record)) {
                    ++outputFailures;
                }
            } catch (const std::exception&) {
                ++outputFailures;
            }
        }
        if (display) {
            display->observe(*work);
        }
    }
}
