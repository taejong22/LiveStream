# 서버 없이 실행하는 이상탐지

`Agent/`와 같은 위치에 있는 C++20 독립 프로토타입입니다. `Detector.cpp`에는 판정 로직이, `Replay.cpp`에는 로그 입력과 모의 시연 데이터가 있습니다. Agent의 `Metric`과 JSON 역직렬화 코드를 그대로 사용합니다.

## 빌드

Visual Studio 2022의 C++ 데스크톱 개발 도구로 `AnomalyDetection.vcxproj`를 열고 `Release | x64`로 빌드합니다. 또는 Developer PowerShell for VS 2022에서 캡스톤 프로젝트 루트로 이동한 후 아래 명령을 실행합니다.

```powershell
msbuild .\AnomalyDetection\AnomalyDetection.vcxproj /p:Configuration=Release /p:Platform=x64
```

## PC 한 대에서 발표용 시연

```powershell
$detector = '.\AnomalyDetection\build\x64\Release\AnomalyDetection.exe'
& $detector --demo
```

39초 분량의 모의 데이터로 PC 네 대를 한 그룹에 넣고, 기다리는 시간 없이 재생합니다. 콘솔에 한글로 PC, 이상 종류, 측정값, 판정 기준과 필요한 연속 관측 횟수를 표시합니다. Visual Studio에서는 프로젝트의 **속성 → 구성 속성 → 디버깅 → 명령 인수**에 `--demo`를 넣고 실행합니다.

발표 중 알림이 발생하는 시점을 보여주려면 시연 인수에 `--realtime`을 추가합니다. 예를 들어 `--demo --realtime`은 시작 시점에 0초 구간을 처리한 뒤 실제 1초마다 다음 구간을 평가합니다. 콘솔에는 매초 `[모의 데이터]`와 PC별 측정값이 먼저 표시되며, 감지나 복구가 확정되는 경우 바로 이어서 이벤트가 표시됩니다. PC-01의 첫 알림은 시작 약 11초 후 표시됩니다. 다른 모의 시연 인수에도 같은 옵션을 쓸 수 있습니다.

자동 처리에 쓸 JSON Lines가 필요하면 시연과 로그 재생 모두에 `--json`을 추가할 수 있습니다. 이 옵션은 감지·복구 이벤트만 출력합니다.

```powershell
& $detector --demo --json
```

| 시나리오 | 기대 결과 |
|---|---|
| 정상 사용과 PC-01의 짧은 CPU 급증 | 알림 없음 |
| PC-01의 지속 CPU 과부하 | 11초에 이상, 16초에 복구 |
| PC-02의 C: 볼륨 공간 부족 | 19초에 이상, 26초에 복구 |
| 같은 그룹의 PC-04만 CPU 사용률이 높음 | 29초 결측으로 연속 카운트가 끊기고, 34초에 이상, 37초에 복구 |

### 한 PC의 평소 사용률과 비교

Visual Studio의 명령 인수를 `--demo-history`로 바꾸거나 PowerShell에서 아래 명령을 실행합니다.

```powershell
& $detector --demo-history
```

PC 한 대의 기준 관측 60회로 중앙값 20%를 만든 뒤 부하를 올립니다. 잠깐 55%에 도달한 구간에는 알림이 없고, 55%가 지속된 구간은 기준보다 35%p 높아 70초에 이상이 감지됩니다. 74초에 복구됩니다. 이 규칙은 실제 로그 재생에도 적용됩니다.

### 한 PC의 메모리 부족 시연

Visual Studio의 명령 인수를 `--demo-memory`로 바꾸거나 PowerShell에서 `& $detector --demo-memory`를 실행합니다. 사용률과 가용 메모리 중 하나만 기준에 걸리거나 두 조건이 잠깐 겹치면 알림이 없습니다. 관측이 빠진 20초 이후 연속 횟수를 다시 세며, 25초에 이상 감지, 30초에 복구 이벤트가 표시됩니다. 실제 로그 재생에서도 메모리 사용률과 가용 메모리 값이 모두 있는 관측으로 판정합니다.

### CPU·메모리 복합 이상 시연

Visual Studio의 명령 인수를 `--demo-combined`로 바꾸거나 PowerShell에서 `& $detector --demo-combined`를 실행합니다. CPU 과부하와 메모리 부족이 각각 발생하는 구간에는 개별 알림만 표시됩니다. 같은 PC에서 두 이상이 활성 상태이고 두 지표가 같은 초에 관측되면 복합 알림을 한 번 표시합니다.

시연에서는 30초에 복합 이상이 감지되고, 37초에 CPU가 복구되면서 복합 이상이 종료됩니다. 메모리 부족은 기존 복구 조건을 충족하는 42초까지 유지됩니다. 실제 로그 재생에도 적용되며 JSON의 복합 이벤트 이름은 `cpu_memory_pressure`입니다.

### 디스크 I/O·GPU·네트워크 트래픽 시연

Visual Studio의 명령 인수에 아래 옵션 중 하나를 넣고 실행합니다.

| 옵션 | 시연 내용 |
|---|---|
| `--demo-disk-io` | DISK-01의 읽기 처리량 증가와 DISK-02의 쓰기 처리량 증가를 각각 보여줍니다. |
| `--demo-gpu` | GPU-01의 고사용률과 GPU-02의 고온을 각각 보여줍니다. |
| `--demo-network` | PC의 수신량 증가와 평소 활성 상태였던 송신량 감소를 보여줍니다. |

디스크와 네트워크의 기준은 각각의 PC·장치·방향별 최근 유효 기준 관측 60개의 중앙값입니다. 증가 감지 기준은 중앙값의 두 배와 중앙값에 최소 증가량(디스크 25 MiB/s, 네트워크 2 MiB/s)을 더한 값 중 큰 값입니다. 복구 기준은 중앙값의 1.25배와 중앙값에 최소 증가량의 절반을 더한 값 중 큰 값입니다. 네트워크 감소는 중앙값이 1 MiB/s 이상일 때만 판단합니다. 처리량은 Agent의 바이트/초를 MiB/s로 바꾸어 표시하며, 증가·감소가 의심되거나 이벤트가 활성 상태인 관측은 기준 갱신에서 제외합니다.

## Agent 로그로 재생

Agent를 빌드한 뒤 실행 파일 경로에서 `Agent.exe --standalone`의 표준 출력을 파일로 저장합니다. 아래 캡처 명령의 실행 파일 경로는 실제 빌드 출력 위치로 바꿉니다. 정상 사용과 부하 구간을 기록한 뒤 Ctrl+C를 눌러 중지합니다.

```powershell
& 'C:\path\to\Agent.exe' --standalone > .\pc-01.jsonl
& $detector --source 'PC-01=pc-01.jsonl'
& $detector --group lab --source 'PC-01=pc-01.jsonl' --source 'PC-02=pc-02.jsonl' --source 'PC-03=pc-03.jsonl' --source 'PC-04=pc-04.jsonl'
```

그룹 비교에는 같은 시간대에 기록된 유사 환경의 PC 로그가 필요합니다. 로그의 `payload.timestamp`(밀리초)를 기준으로 정렬하고, 한 초 안에 중복 관측이 있으면 PC별 최신 관측을 사용합니다. 단일 PC 로그도 CPU·볼륨 규칙으로 재생됩니다. 실측 로그 파일에는 장치와 네트워크 메타데이터가 포함될 수 있습니다.

## 실제 Agent를 서버 없이 바로 보기

캡스톤 프로젝트 루트의 PowerShell에서 빌드된 Agent를 탐지기의 표준 입력에 연결합니다. `$agent`는 실제 Agent 빌드 위치로 지정합니다. Visual Studio에서 두 프로젝트를 빌드했다면 통합 터미널에서도 아래 명령을 실행할 수 있습니다.

```powershell
$agent = '.\AnomalyDetection\build\agent-verification\Agent.exe'
$detector = '.\AnomalyDetection\build\x64\Release\AnomalyDetection.exe'
$utf8 = [System.Text.UTF8Encoding]::new($false)
[Console]::OutputEncoding = $utf8
$OutputEncoding = $utf8
& $agent --standalone | & $detector --live PC-01
```

Agent가 보내는 각 새 1초 관측을 표시하고, 감지·복구 이벤트는 해당 관측 직후 출력합니다. 같은 초의 반복 입력과 이전 시각의 기록은 건너뛰고, 시간적 판정에 필요한 기준 관측은 같은 실행에서 누적합니다. 이 모드는 Agent 한 대를 분석하며, 그룹 편차는 여러 PC 로그 재생에서 검증할 수 있습니다. `--json`을 추가하면 이벤트만 JSON Lines로 출력합니다. Ctrl+C로 종료합니다.

## 초기 판정 기준

| 이상 | 이상 열림 | 복구 |
|---|---|---|
| CPU 지속 과부하 | 90% 이상 연속 5회 | 80% 이하 연속 3회 |
| 볼륨 공간 부족 | 95% 이상 연속 3회 | 90% 이하 연속 3회 |
| 그룹 CPU 편차 | 다른 PC 3대 이상의 동시 관측 중앙값보다 30%p 이상 높은 상태 연속 5회 | 편차 15%p 이하 연속 3회 |
| 평소 대비 CPU 사용률 증가 | 같은 PC의 기준 관측 60회 중앙값보다 25%p 이상 높은 상태 연속 5회 | 편차 10%p 이하 연속 3회 |
| 메모리 부족 | 사용률 90% 이상 **및** 가용 메모리 1024 MiB 이하 연속 5회 | 사용률 85% 이하 **또는** 가용 메모리 1536 MiB 이상 연속 3회 |
| 디스크 I/O 또는 네트워크 트래픽 증가 | 방향별 증가 감지 기준 이상 연속 5회 | 방향별 복구 기준 이하 연속 3회 |
| 네트워크 트래픽 감소 | 평소 중앙값의 25% 이하 연속 5회 | 평소 중앙값의 60% 이상 연속 3회 |
| GPU 고사용률 지속 | 사용률 95% 이상 연속 5회 | 85% 이하 연속 3회 |
| GPU 고온 | 온도 85°C 이상 연속 5회 | 80°C 이하 연속 3회 |

시간적 분석의 기준은 PC마다 따로 유지하고 로그 재생마다 다시 계산합니다. 초반 60개 유효 관측으로 기준을 만들며, CPU 사용률 90% 이상인 값, 기준에서 25%p 이상 높은 값, 이상이 열린 상태의 값은 기준 갱신에서 제외합니다. 실제 검증 로그는 대표적인 정상 작업 구간부터 기록하세요.

결측값이나 관측 공백으로 유효한 1초 구간이 하나라도 빠지면 카운트를 다시 시작합니다. 열린 이상은 복구 조건이 관측될 때 닫힙니다. JSON 출력의 `condition_since_ms`와 `timestamp_ms` 차이로 연속 조건 성립 시작부터 이벤트까지의 지연을 계산할 수 있습니다. 위 기준은 시연용 초기값입니다.

```powershell
& .\AnomalyDetection\Test-Replay.ps1
```
