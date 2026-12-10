#pragma once

#include "Storage.h"

#include <atomic>
#include <memory>
#include <string>

struct DisplayCounters {
    std::atomic_uint64_t connections{}, authenticated{};
    std::atomic_uint64_t metadata{}, metrics{}, heartbeats{};
    std::atomic_uint64_t protocolErrors{}, invalidMetrics{}, acceptedMetrics{}, droppedMetrics{};
};

class ConsoleDisplay {
public:
    explicit ConsoleDisplay(bool requested);
    ~ConsoleDisplay();

    bool available() const;
    void start(StorageQueue& queue, const char* address, unsigned short port, bool allowInput) noexcept;
    void observe(StorageQueue::Work& work) noexcept;

    DisplayCounters counters;

private:
    struct State;
    std::unique_ptr<State> state;
};
