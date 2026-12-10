#pragma once

#include <cstdint>
#include <string>
#include <vector>
#include <optional>

struct CpuMetric {
	std::optional<float> cpu_usage;                // CPU 전체 사용률
	std::optional<float> cpu_temperature;  // CPU 온도 (°C)
};

struct MemoryMetric {
	std::optional<float> memory_usage;          // RAM 사용률
	std::optional<std::uint64_t> memory_used;      // 사용 중인 메모리 (byte)
	std::optional<std::uint64_t> memory_available; // 현재 사용 가능한 메모리 (byte)
};

struct DiskIo {
	std::string disk_id;               // 디스크 식별자

	std::optional<std::uint64_t> disk_read_rate;  // 디스크 읽기 속도 (byte/s)
	std::optional<std::uint64_t> disk_write_rate; // 디스크 쓰기 속도 (byte/s)
};

struct VolumeMetric {
	std::string volume_id;   // 볼륨(C 드라이브, D 드라이브 등) 식별자

	std::optional<float> disk_usage; // 볼륨 저장 공간 사용률 (%)
};

struct DiskMetric {
	std::optional<std::vector<DiskIo>> physical_disks;
	std::optional<std::vector<VolumeMetric>> volumes;

};

struct NetworkMetric {
	std::optional<float> rtt;                // 중앙 서버와의 RTT(왕복 지연 시간)
	std::optional<float> jitter;             // RTT 변동 정도
	std::optional<float> packet_loss;        // 패킷 손실률 (%)

	std::optional<std::uint64_t> upload_rate;   // 초당 송신량 (byte/s)
	std::optional<std::uint64_t> download_rate; // 초당 수신량 (byte/s)

	std::optional<bool> connection_status;  // 네트워크 연결 상태
};

struct GpuMetric {
	std::string gpu_id;                       // GPU 식별자

	std::optional<float> gpu_usage;           // GPU 사용률 (%)
	std::optional<std::uint64_t> memory_used; // GPU 메모리 사용량 (byte)
	std::optional<float> temperature;         // GPU 온도 (°C)
};

struct Metric {
	CpuMetric cpu;
	MemoryMetric memory;
	DiskMetric disk;
	NetworkMetric network;
	std::optional<std::vector<GpuMetric>> gpus;

	std::uint64_t system_uptime = 0; // 시스템 부팅 이후 경과 시간 (s)
	std::optional<std::uint64_t> timestamp;     // 성능 데이터 측정 시각 (ms)
};