param(
    [string] $Executable = (Join-Path $PSScriptRoot 'build/x64/Release/AnomalyDetection.exe')
)

$ErrorActionPreference = 'Stop'

$events = @(& $Executable --demo --json | ConvertFrom-Json)
if ($LASTEXITCODE -ne 0) { throw 'Demo failed' }
$expected = @(
    'PC-01,cpu_usage,opened,11'
    'PC-01,cpu_usage,recovered,16'
    'PC-02,disk_usage,opened,19'
    'PC-02,disk_usage,recovered,26'
    'PC-04,cpu_above_peers,opened,34'
    'PC-04,cpu_above_peers,recovered,37'
)
$actual = @($events | ForEach-Object {
    '{0},{1},{2},{3}' -f $_.pc_id, $_.metric, $_.status, $_.demo_second
})
if (($actual -join '|') -ne ($expected -join '|') -or
    $events[4].peer_median_pct -ne 30 -or $events[4].condition_since_ms -ne 1800000030000) {
    throw "Unexpected demo events: $($actual -join ' | ')"
}
Write-Output 'PASS: four-PC demo and missing-value behavior'

$historyEvents = @(& $Executable --demo-history --json | ConvertFrom-Json)
if ($LASTEXITCODE -ne 0 -or $historyEvents.Count -ne 2 -or
    $historyEvents[0].metric -ne 'cpu_above_history' -or $historyEvents[0].status -ne 'opened' -or
    $historyEvents[0].demo_second -ne 70 -or $historyEvents[0].condition_since_ms -ne 1800000066000 -or
    $historyEvents[0].cpu_usage_pct -ne 55 -or $historyEvents[0].observed -ne 35 -or
    $historyEvents[0].history_median_pct -ne 20 -or $historyEvents[0].history_sample_count -ne 60 -or
    $historyEvents[1].metric -ne 'cpu_above_history' -or $historyEvents[1].status -ne 'recovered' -or
    $historyEvents[1].demo_second -ne 74 -or $historyEvents[1].history_median_pct -ne 20) {
    throw 'Unexpected events from CPU history replay'
}
Write-Output 'PASS: CPU history detects a sustained deviation below the absolute CPU limit'

$memoryEvents = @(& $Executable --demo-memory --json | ConvertFrom-Json)
if ($LASTEXITCODE -ne 0 -or $memoryEvents.Count -ne 2 -or
    $memoryEvents[0].metric -ne 'memory_pressure' -or $memoryEvents[0].status -ne 'opened' -or
    $memoryEvents[0].demo_second -ne 25 -or $memoryEvents[0].condition_since_ms -ne 1800000021000 -or
    $memoryEvents[0].observed -ne 94 -or $memoryEvents[0].available_memory_bytes -ne 768MB -or
    $memoryEvents[0].available_memory_threshold_bytes -ne 1GB -or
    $memoryEvents[1].metric -ne 'memory_pressure' -or $memoryEvents[1].status -ne 'recovered' -or
    $memoryEvents[1].demo_second -ne 30 -or $memoryEvents[1].observed -ne 88 -or
    $memoryEvents[1].available_memory_bytes -ne 1536MB -or
    $memoryEvents[1].available_memory_threshold_bytes -ne 1536MB) {
    throw 'Unexpected events from memory pressure replay'
}
Write-Output 'PASS: memory pressure requires both conditions, ignores short and missing readings, and recovers'

$combinedEvents = @(& $Executable --demo-combined --json | ConvertFrom-Json)
if ($LASTEXITCODE -ne 0) { throw 'Combined demo failed' }
$expectedCombinedSequence = @(
    'cpu_usage,opened,6'
    'cpu_usage,recovered,11'
    'memory_pressure,opened,18'
    'memory_pressure,recovered,23'
    'cpu_usage,opened,30'
    'memory_pressure,opened,30'
    'cpu_memory_pressure,opened,30'
    'cpu_usage,recovered,37'
    'cpu_memory_pressure,recovered,37'
    'memory_pressure,recovered,42'
)
$actualCombinedSequence = @($combinedEvents | ForEach-Object {
    '{0},{1},{2}' -f $_.metric, $_.status, $_.demo_second
})
if (($actualCombinedSequence -join '|') -ne ($expectedCombinedSequence -join '|') -or
    -not $combinedEvents[6].cpu_overload_active -or -not $combinedEvents[6].memory_pressure_active -or
    $combinedEvents[6].cpu_usage_pct -ne 96 -or $combinedEvents[6].memory_usage_pct -ne 94 -or
    $combinedEvents[6].available_memory_bytes -ne 768MB -or
    $combinedEvents[8].cpu_overload_active -or -not $combinedEvents[8].memory_pressure_active) {
    throw 'Unexpected events from CPU and memory overlap replay'
}
Write-Output 'PASS: CPU and memory overlap opens once and ends on first component recovery'

$liveInput = foreach ($second in @(0, 1, 2, 2, 1, 3, 4, 5, 6, 7)) {
    $usage = if ($second -lt 5) { 96 } else { 30 }
    $payload = [ordered]@{
        cpu = @{ cpu_usage = $usage }
        memory = @{}
        disk = @{}
        network = @{}
        system_uptime = $second
        timestamp = $second * 1000
    }
    [ordered]@{ type = 'metric'; payload = $payload } | ConvertTo-Json -Compress -Depth 5
}
$liveEvents = @($liveInput | & $Executable --live live-pc --json | ConvertFrom-Json)
if ($LASTEXITCODE -ne 0 -or $liveEvents.Count -ne 2 -or
    $liveEvents[0].pc_id -ne 'live-pc' -or $liveEvents[0].status -ne 'opened' -or
    $liveEvents[0].timestamp_ms -ne 4000 -or $liveEvents[1].status -ne 'recovered' -or
    $liveEvents[1].timestamp_ms -ne 7000) {
    throw 'Unexpected live Agent events'
}
Write-Output 'PASS: live input retains detector state and skips duplicate and older observations'

$deviceCases = @(
    @{
        Argument = '--demo-disk-io'
        Unit = 'mebibytes_per_second'
        Expected = @(
            'disk_read_spike,DISK-01,opened,69'
            'disk_read_spike,DISK-01,recovered,74'
            'disk_write_spike,DISK-02,opened,79'
            'disk_write_spike,DISK-02,recovered,83'
        )
    }
    @{
        Argument = '--demo-gpu'
        Unit = 'percent'
        Expected = @(
            'gpu_usage,GPU-01,opened,11'
            'gpu_usage,GPU-01,recovered,16'
            'gpu_temperature,GPU-02,opened,24'
            'gpu_temperature,GPU-02,recovered,29'
        )
    }
    @{
        Argument = '--demo-network'
        Unit = 'mebibytes_per_second'
        Expected = @(
            'network_download_spike,network,opened,69'
            'network_download_spike,network,recovered,74'
            'network_upload_drop,network,opened,80'
            'network_upload_drop,network,recovered,86'
        )
    }
)
foreach ($case in $deviceCases) {
    $events = @(& $Executable $case.Argument --json | ConvertFrom-Json)
    if ($LASTEXITCODE -ne 0) { throw "Failed $($case.Argument)" }
    $actual = @($events | ForEach-Object {
        '{0},{1},{2},{3}' -f $_.metric, $_.resource, $_.status, $_.demo_second
    })
    if (($actual -join '|') -ne ($case.Expected -join '|') -or $events[0].unit -ne $case.Unit) {
        throw "Unexpected events for $($case.Argument): $($actual -join ' | ')"
    }
    switch ($case.Argument) {
        '--demo-disk-io' {
            if ($events[0].baseline_median -ne 5 -or $events[0].threshold -ne 30 -or
                $events[2].baseline_median -ne 3 -or $events[2].observed -ne 45) {
                throw 'Unexpected per-disk baselines'
            }
        }
        '--demo-gpu' {
            if ($events[2].unit -ne 'celsius' -or $events[2].observed -ne 90) {
                throw 'Unexpected GPU temperature evidence'
            }
        }
        '--demo-network' {
            if ($events[2].baseline_median -ne 4 -or $events[2].observed -ne 0 -or
                $events[2].comparison -ne 'at_most' -or $events[3].comparison -ne 'at_least') {
                throw 'Unexpected network decrease evidence'
            }
        }
    }
    Write-Output "PASS: $($case.Argument)"
}

$logPath = [System.IO.Path]::GetTempFileName()
try {
    $lines = @('{"type":"metadata","changed":true,"payload":{}}')
    $lines += @(4, 3, 2, 1, 0, 2, 5, 6, 7) | ForEach-Object -Begin { $index = 0 } -Process {
        $cpu = if ($index -eq 5) { $null } else { 96 }
        $index++
        $payload = [ordered]@{
            cpu = @{ cpu_usage = $cpu }
            memory = @{}
            disk = @{}
            network = @{}
            system_uptime = $_
            timestamp = $_ * 1000
        }
        [ordered]@{ type = 'metric'; payload = $payload } | ConvertTo-Json -Compress -Depth 5
    }
    Set-Content -LiteralPath $logPath -Value $lines -Encoding Unicode
    $events = @(& $Executable --json --source "actual-pc=$logPath" | ConvertFrom-Json)
    if ($LASTEXITCODE -ne 0 -or $events.Count -ne 1 -or $events[0].status -ne 'opened' -or
        $events[0].pc_id -ne 'actual-pc' -or $events[0].timestamp_ms -ne 7000) {
        throw 'Unexpected events from Agent JSONL replay'
    }
    Write-Output 'PASS: UTF-16 Agent JSONL, duplicate timestamps and out-of-order records'

    $deviceLines = foreach ($second in 0..68) {
        $elevated = $second -ge 60 -and $second -le 65
        $payload = [ordered]@{
            cpu = @{}
            memory = @{}
            disk = @{
                physical_disks = @(@{
                    disk_id = 'agent-disk'
                    disk_read_rate = if ($elevated) { 40MB } else { 4MB }
                })
            }
            network = @{
                upload_rate = if ($elevated) { 8MB } else { 2MB }
                download_rate = 0
            }
            gpus = @(@{
                gpu_id = 'agent-gpu'
                temperature = if ($elevated) { 89 } else { 70 }
            })
            system_uptime = $second
            timestamp = $second * 1000
        }
        [ordered]@{ type = 'metric'; payload = $payload } | ConvertTo-Json -Compress -Depth 6
    }
    Set-Content -LiteralPath $logPath -Value $deviceLines -Encoding UTF8
    $deviceEvents = @(& $Executable --json --source "agent-pc=$logPath" | ConvertFrom-Json)
    if ($LASTEXITCODE -ne 0 -or $deviceEvents.Count -ne 6) { throw 'Device log replay failed' }
    $expectedMetrics = @('disk_read_spike', 'gpu_temperature', 'network_upload_spike')
    foreach ($metric in $expectedMetrics) {
        $transitions = @($deviceEvents | Where-Object metric -eq $metric)
        if ($transitions.Count -ne 2 -or $transitions[0].status -ne 'opened' -or
            $transitions[0].timestamp_ms -ne 64000 -or $transitions[1].status -ne 'recovered' -or
            $transitions[1].timestamp_ms -ne 68000) {
            throw "Unexpected Agent log events for $metric"
        }
    }
    Write-Output 'PASS: Agent-shaped disk, GPU and network records through the source reader'
} finally {
    Remove-Item -LiteralPath $logPath
}
