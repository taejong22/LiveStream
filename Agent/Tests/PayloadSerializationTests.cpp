#include "Common/PayloadSerialization.h"

#include <bit>
#include <cstdlib>
#include <iostream>
#include <limits>

namespace {

using namespace PayloadSerialization;

constexpr std::uint64_t largest = (std::numeric_limits<std::uint64_t>::max)();
constexpr std::uint64_t above_binary64_integer_range = 9007199254740993ULL;

void check(bool condition, const char* message) {
    if (!condition) {
        std::cerr << "Failed: " << message << '\n';
        std::exit(EXIT_FAILURE);
    }
}

void testMetadataRoundTrip() {
    PcMetadata source{};
    source.cpu_model = "CPU \"A\" \\ path\n";
    source.logical_processor_count = (std::numeric_limits<std::uint32_t>::max)();
    source.gpus = std::vector<GpuInfo>{{"PCI\\GPU-1", "GPU \xED\x95\x9C", "10.2", above_binary64_integer_range}};
    source.total_memory = largest;
    source.disks = std::vector<DiskInfo>{
        {"SCSI\\DISK-A", "SSD A", above_binary64_integer_range, DiskType::SSD},
        {"SCSI\\DISK-B", std::nullopt, 0, DiskType::HDD}
    };
    source.os_type = OperatingSystem::MacOS;
    source.os_version = "";
    source.network_interfaces = std::vector<NetworkAdapter>{
        {"{adapter-id}", "2001:db8::5", "00:11:22:33:44:55", "Ethernet", 2500000000ULL,
            std::vector<std::string>{"2001:db8::1", "192.0.2.1"}, std::vector<std::string>{}}
    };

    constexpr auto expected =
        R"({"cpu_model":"CPU \"A\" \\ path\u000a","logical_processor_count":4294967295,)"
        R"("gpus":[{"gpu_id":"PCI\\GPU-1","gpu_model":"GPU )" "\xED\x95\x9C"
        R"(","driver_version":"10.2","memory_total":9007199254740993}],"total_memory":18446744073709551615,)"
        R"("disks":[{"disk_id":"SCSI\\DISK-A","disk_model":"SSD A","total_capacity":9007199254740993,"disk_type":"SSD"},)"
        R"({"disk_id":"SCSI\\DISK-B","disk_model":null,"total_capacity":0,"disk_type":"HDD"}],)"
        R"("os_type":"MacOS","os_version":"","network_interfaces":[{"interface_id":"{adapter-id}",)"
        R"("ip_address":"2001:db8::5","mac_address":"00:11:22:33:44:55","network_interface_name":"Ethernet",)"
        R"("link_speed":2500000000,"gateways":["2001:db8::1","192.0.2.1"],"dns_servers":[]}]})";
    const auto encoded = serializeMetadata(source);
    check(encoded && *encoded == expected, "metadata matches every documented JSON field and unit");
    const auto decoded = deserializeMetadata(expected);
    check(decoded && serializeMetadata(*decoded) == encoded, "metadata round trip");
    check(decoded->gpus->front().gpu_id == "PCI\\GPU-1"
        && decoded->network_interfaces->front().interface_id == "{adapter-id}",
        "metadata identifiers are unchanged");
    check(decoded->total_memory == largest && decoded->gpus->front().memory_total == above_binary64_integer_range
        && decoded->disks->back().total_capacity == 0 && !decoded->disks->back().disk_model
        && decoded->network_interfaces->front().dns_servers
        && decoded->network_interfaces->front().dns_servers->empty(),
        "uint64, zero, optional string and engaged empty array");
}

void testMetricRoundTrip() {
    Metric source{};
    source.cpu = {12.5f, -0.0f};
    source.memory = {0.125f, largest, above_binary64_integer_range};
    source.disk.physical_disks = std::vector<DiskIo>{
        {"SCSI\\DISK-A", above_binary64_integer_range, 0}, {"SCSI\\DISK-B", std::nullopt, largest}
    };
    source.disk.volumes = std::vector<VolumeMetric>{{"\\\\?\\Volume{guid}\\", 99.5f}, {"C:", std::nullopt}};
    source.network = {0.0f, std::nullopt, 2.5f, 0, largest, false};
    source.gpus = std::vector<GpuMetric>{{"PCI\\GPU-1", 42.5f, above_binary64_integer_range, 35.25f}};
    source.system_uptime = above_binary64_integer_range;
    source.timestamp = 1796568112345ULL;

    constexpr auto expected =
        R"({"cpu":{"cpu_usage":12.5,"cpu_temperature":-0},"memory":{"memory_usage":0.125,)"
        R"("memory_used":18446744073709551615,"memory_available":9007199254740993},)"
        R"("disk":{"physical_disks":[{"disk_id":"SCSI\\DISK-A","disk_read_rate":9007199254740993,"disk_write_rate":0},)"
        R"({"disk_id":"SCSI\\DISK-B","disk_read_rate":null,"disk_write_rate":18446744073709551615}],)"
        R"("volumes":[{"volume_id":"\\\\?\\Volume{guid}\\","disk_usage":99.5},{"volume_id":"C:","disk_usage":null}]},)"
        R"("network":{"rtt":0,"jitter":null,"packet_loss":2.5,"upload_rate":0,"download_rate":18446744073709551615,)"
        R"("connection_status":false},"gpus":[{"gpu_id":"PCI\\GPU-1","gpu_usage":42.5,"memory_used":9007199254740993,)"
        R"("temperature":35.25}],"system_uptime":9007199254740993,"timestamp":1796568112345})";

    const auto encoded = serializeMetric(source);
    check(encoded && *encoded == expected, "metric matches every documented JSON field and unit");
    const auto decoded = deserializeMetric(expected);
    check(decoded && serializeMetric(*decoded) == encoded, "metric round trip");
    check(decoded->disk.physical_disks->front().disk_id == "SCSI\\DISK-A"
        && decoded->gpus->front().gpu_id == "PCI\\GPU-1", "metric shares metadata device identifiers");
    check(decoded->network.connection_status == false && decoded->network.rtt == 0.0f && !decoded->network.jitter,
        "false, zero and null remain distinct");
    check(decoded->cpu.cpu_temperature
        && std::bit_cast<std::uint32_t>(*decoded->cpu.cpu_temperature) == std::bit_cast<std::uint32_t>(-0.0f),
        "negative zero retains its original float bits");

    for (const auto value : {std::numeric_limits<float>::denorm_min(), (std::numeric_limits<float>::max)(),
        (std::numeric_limits<float>::lowest)(), 1.0f / 3.0f}) {
        source.cpu.cpu_usage = value;
        const auto payload = serializeMetric(source);
        check(payload.has_value(), "finite float can be encoded");
        const auto sample = deserializeMetric(*payload);
        check(sample && sample->cpu.cpu_usage
            && std::bit_cast<std::uint32_t>(*sample->cpu.cpu_usage) == std::bit_cast<std::uint32_t>(value),
            "finite float round trip is bit exact");
    }
}

void testNullAndEnum() {
    const auto metadata = deserializeMetadata(
        R"( {"network_interfaces": [], "disks": null, "gpus": [], "os_type": "Linux"} )");
    check(metadata && metadata->os_type == OperatingSystem::Linux && metadata->network_interfaces
        && metadata->network_interfaces->empty() && !metadata->disks && metadata->gpus
        && metadata->gpus->empty() && !metadata->total_memory, "null and missing optional values versus empty arrays");

    const auto linux_payload = serializeMetadata(*metadata);
    check(linux_payload && linux_payload->find(R"("total_memory":null)") != std::string::npos,
        "writer emits null for omitted optional members");

    auto other = deserializeMetadata(R"({"os_type":"Unknown","disks":[{"disk_id":"id","disk_type":"Unknown"}]})");
    check(other && other->os_type == OperatingSystem::Unknown
        && other->disks->front().disk_type == DiskType::Unknown, "enum Unknown remains an enum value");
    other->disks->front().disk_type.reset();
    other->os_type = OperatingSystem::Windows;
    const auto windows_payload = serializeMetadata(*other);
    const auto windows = windows_payload ? deserializeMetadata(*windows_payload) : std::nullopt;
    check(windows && windows->os_type == OperatingSystem::Windows
        && !windows->disks->front().disk_type, "optional enum null remains distinct");

    const auto metric = deserializeMetric(
        R"({"timestamp":0,"network":{"connection_status":true},"cpu":{},"memory":{},"disk":{"volumes":[]},"system_uptime":0})");
    check(metric && metric->timestamp == 0 && metric->network.connection_status == true
        && !metric->disk.physical_disks && metric->disk.volumes && metric->disk.volumes->empty()
        && !metric->gpus, "out of order objects and optional metric fields");
}

void testStrings() {
    const auto decoded = deserializeMetadata(
        R"({"os_type":"Windows","cpu_model":"\uD83D\uDE00\/\uD55C\u0000\b\f\n\r\t\"\\","os_vers\u0069on":""})");
    std::string expected = "\xF0\x9F\x98\x80/\xED\x95\x9C";
    constexpr char suffix[] = "\0\b\f\n\r\t\"\\";
    expected.append(suffix, sizeof(suffix) - 1);
    check(decoded && decoded->cpu_model == expected && decoded->os_version == "", "Unicode and JSON escape decoding");
    const auto encoded = serializeMetadata(*decoded);
    const auto round_trip = encoded ? deserializeMetadata(*encoded) : std::nullopt;
    check(round_trip && round_trip->cpu_model == expected, "embedded NUL and UTF-8 survive round trip");

    PcMetadata source{};
    source.cpu_model = std::string("\xC0\x80", 2);
    check(!serializeMetadata(source), "encoding rejects invalid UTF-8");
}

void testInvalidPayloads() {
    for (const std::string_view payload : {
        "", "null", "[]", "{}", R"({"os_type":null})", R"({"os_type":0})", R"({"os_type":"Other"})",
        R"({"os_type":"Windows","os_type":"Linux"})", R"({"os_type":"Windows","metadata":[]})",
        R"({"os_type":"Windows","disks":[{}]})", R"({"os_type":"Windows","disks":[null]})",
        R"({"os_type":"Windows","disks":[{"disk_id":"id","disk_type":"NVMe"}]})",
        R"({"os_type":"Windows","network_interfaces":[{"intetface_id":"id"}]})",
        R"({"os_type":"Windows","logical_processor_count":4294967296})",
        R"({"os_type":"Windows","total_memory":18446744073709551616})",
        R"({"os_type":"Windows","total_memory":-1})", R"({"os_type":"Windows","total_memory":1.5})",
        R"({"os_type":"Windows","total_memory":00})", R"({"os_type":"Windows","total_memory":+1})",
        R"({"os_type":"Windows","total_memory":nullify})", R"({"os_type":"Windows",})",
        R"({"os_type":"Windows"}{})", R"({"os_type":"Windows","cpu_model":"\uD800"})",
        R"({"os_type":"Windows","cpu_model":"\uD800\u0041"})", R"({"os_type":"Windows","cpu_model":"\uDC00"})",
        R"({"os_type":"Windows","cpu_model":"\uZZZZ"})", R"({"os_type":"Windows","cpu_model":"\x0A"})",
        "{\"os_type\":\"Windows\",\"cpu_model\":\"\xED\xA0\x80\"}",
        "{\"os_type\":\"Windows\",\"cpu_model\":\"\xF4\x90\x80\x80\"}",
        "{\"os_type\":\"Windows\",\"cpu_model\":\"\x01\"}"
    }) {
        check(!deserializeMetadata(payload), "invalid metadata is rejected");
    }

    for (const std::string_view payload : {
        R"({"cpu":{},"memory":{},"disk":{},"network":{}})",
        R"({"cpu":{},"memory":{},"disk":{},"network":{},"system_uptime":null})",
        R"({"cpu":null,"memory":{},"disk":{},"network":{},"system_uptime":0})",
        R"({"cpu":{},"memory":{},"disk":{"volumes":[{"volume_id":"C:"},]},"network":{},"system_uptime":0})",
        R"({"cpu":{},"memory":{},"disk":{},"network":{"connection_status":0},"system_uptime":0})",
        R"({"cpu":{"cpu_usage":1e999},"memory":{},"disk":{},"network":{},"system_uptime":0})",
        R"({"cpu":{"cpu_usage":1.},"memory":{},"disk":{},"network":{},"system_uptime":0})",
        R"({"cpu":{"cpu_usage":1e-},"memory":{},"disk":{},"network":{},"system_uptime":0})"
    }) {
        check(!deserializeMetric(payload), "invalid metric is rejected");
    }

    Metric source{};
    source.cpu.cpu_usage = std::numeric_limits<float>::infinity();
    check(!serializeMetric(source), "cannot silently encode infinity as null");
    source.cpu.cpu_usage = std::numeric_limits<float>::quiet_NaN();
    check(!serializeMetric(source), "cannot silently encode NaN as null");
    PcMetadata metadata{};
    metadata.os_type = static_cast<OperatingSystem>(99);
    check(!serializeMetadata(metadata), "cannot silently encode an invalid enum");
}

void testControlPayloads() {
    const std::string_view token = R"(token"with\escapes)";
    const auto registration = serializeRegistrationToken(token);
    check(registration == R"({"token":"token\"with\\escapes"})"
        && deserializeRegistrationToken(*registration) == token,
        "REGISTER token uses the shared JSON escaping");
    check(!serializeRegistrationToken("") && !deserializeRegistrationToken(R"({"token":""})")
        && !deserializeRegistrationToken(R"({"token":"a","token":"b"})"),
        "REGISTER requires one nonempty token");

    const auto error = deserializeError(R"({"for_type":255,"code":"BAD_TYPE"})");
    check(error && error->code == "BAD_TYPE" && error->forType == 255,
        "ERROR decodes its code and full byte-sized message type");
    check(!deserializeError(R"({"code":"BUSY","for_type":256})")
        && !deserializeError(R"({"code":"BUSY"})") && !deserializeError(R"({"code":"","for_type":1})"),
        "ERROR rejects missing or invalid fields");
}

} // namespace

int main() {
    testMetadataRoundTrip();
    testMetricRoundTrip();
    testNullAndEnum();
    testStrings();
    testInvalidPayloads();
    testControlPayloads();
    std::cout << "PASS: Metadata and Metric JSON round trips, schema fields, precise numbers, Unicode and invalid inputs\n";
}
