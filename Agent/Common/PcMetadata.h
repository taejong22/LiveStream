#pragma once

#include "Platform.h"

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

enum class DiskType {
	SSD,
	HDD,
	Unknown
};

struct DiskInfo {
	std::string disk_id;                    // Disk 식별자
	std::optional<std::string> disk_model;                 // Disk 모델명

	std::optional<std::uint64_t> total_capacity;       // 디스크 전체 용량 (byte)
	std::optional<DiskType> disk_type; // Disk 타입(SSD, HDD)
};

struct NetworkAdapter {
	std::string interface_id;             // 네트워크 인터페이스 식별자
	std::optional<std::string> ip_address;               // ip 주소
	std::optional<std::string> mac_address;              // mac 주소
	std::optional<std::string> network_interface_name;   // 네트워크 종류 (Wi-Fi, 이더넷 등)

	std::optional<std::uint64_t> link_speed;              // 네트워크 인터페이스 링크 속도 (bps)

	std::optional<std::vector<std::string>> gateways;    // 기본 게이트웨이 주소 목록
	std::optional<std::vector<std::string>> dns_servers; // 도메인 이름을 IP 주소로 변환하는 데 사용되는 서버
};

struct GpuInfo {
	std::string gpu_id;              // GPU 식별자
	std::optional<std::string> gpu_model;           // GPU 모델명
	std::optional<std::string> driver_version;      // 그래픽 드라이버 버전

	std::optional<std::uint64_t> memory_total;  // GPU 전용 메모리 용량 (byte)
};

struct PcMetadata {
	/* CPU */
	std::optional<std::string> cpu_model;                              // CPU 모델명
	std::optional<uint32_t> logical_processor_count;               // 논리 프로세서 수

	/* GPU */
	std::optional<std::vector<GpuInfo>> gpus;                          // GPU 정보

	/* Memory */
	std::optional<std::uint64_t> total_memory;                     // 전체 물리 메모리 (byte)

	/* Disk */
	std::optional<std::vector<DiskInfo>> disks;                        // Disk 정보

	/* Operating System */
	OperatingSystem os_type = OperatingSystem::Unknown; // 운영체제 종류 (Windows, Linux, MacOS)
	std::optional<std::string> os_version;                             // 운영체제 버전 (Windows 10 Home, Windows 11 Pro, Ubuntu 24.04.1 LTS 등)

	/* Network */
	std::optional<std::vector<NetworkAdapter>> network_interfaces;     // 네트워크 정보
};