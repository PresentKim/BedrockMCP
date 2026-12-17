#Requires -RunAsAdministrator
<#
.SYNOPSIS
Waits for a Minecraft process that is terminated but not released, then records a kernel CPU trace of it.
.DESCRIPTION
Only watches; it never closes or starts the game. The trace covers the whole system for a few seconds
and shows which driver the remaining thread runs in. Stops after the first trace.
#>
param(
    [int]$StuckSeconds = 10,
    [int]$TraceSeconds = 10,
    [string]$OutputFolder = (Join-Path $env:LOCALAPPDATA 'BedrockMCP\stuck-exit'),
    [string]$ProcessName = 'Minecraft.Windows'
)
$ErrorActionPreference = 'Stop'
New-Item -ItemType Directory -Force $OutputFolder | Out-Null
$firstSeen = @{}
"watching $ProcessName; traces go to $OutputFolder (Ctrl+C stops)"
while ($true) {
    foreach ($process in @(Get-Process -Name $ProcessName -ErrorAction SilentlyContinue | Where-Object HasExited)) {
        $key = "$($process.Id)-$($process.StartTime.Ticks)"
        if (-not $firstSeen[$key]) { $firstSeen[$key] = Get-Date }
        if (((Get-Date) - $firstSeen[$key]).TotalSeconds -lt $StuckSeconds) { continue }

        $base = Join-Path $OutputFolder "$(Get-Date -Format yyyyMMdd-HHmmss)-pid$($process.Id)"
        $process.Threads | Select-Object Id, ThreadState, WaitReason, PrivilegedProcessorTime |
            Format-Table -AutoSize | Out-File "$base.txt" -Encoding utf8
        "handles $($process.HandleCount), working set $($process.WorkingSet64)" | Out-File "$base.txt" -Append -Encoding utf8
        wpr.exe -start CPU -filemode
        if ($LASTEXITCODE) { throw "wpr -start failed ($LASTEXITCODE)" }
        Start-Sleep -Seconds $TraceSeconds
        wpr.exe -stop "$base.etl"
        if ($LASTEXITCODE) { throw "wpr -stop failed ($LASTEXITCODE)" }
        "recorded $base.etl"
        return
    }
    Start-Sleep -Seconds 2
}
