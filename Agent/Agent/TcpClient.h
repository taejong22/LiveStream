#pragma once

#include "Common/Metric.h"
#include "Common/PcMetadata.h"

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>

class TcpClient {
public:
    struct Settings {
        std::string address;
        std::uint16_t port = 0;
        std::uint64_t pcId = 0;
        std::string registrationBody;
    };

    static std::optional<Settings> loadSettings(const char* path);
    explicit TcpClient(Settings settings);

    void publishMetadata(const PcMetadata& snapshot);
    void publishMetric(Metric sample);
    void requestStop();

private:
    void run(std::stop_token stop, const Settings& settings);
    bool runSession(std::stop_token stop, const Settings& settings, std::chrono::seconds& backoff);

    // Each slot holds only the latest value, including while the socket is down.
    std::mutex mutex;
    std::condition_variable_any wake;
    std::shared_ptr<const PcMetadata> metadata;
    std::unique_ptr<const Metric> metric;
    std::jthread worker;
};
