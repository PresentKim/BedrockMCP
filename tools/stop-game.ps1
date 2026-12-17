<#
.SYNOPSIS
Closes Minecraft, ends it by force if it stays open, and reports whether the process is really gone.
.DESCRIPTION
Exit codes: 0 the process is gone (or was not running), 1 it could not be ended,
2 it is already terminated but a driver still holds one of its threads in the kernel.
In the last case another kill has no effect; wait for it to leave or restart Windows.
.EXAMPLE
.\stop-game.ps1
.EXAMPLE
.\stop-game.ps1 -ProcessId 16340 -GraceSeconds 0
#>
param(
    [int]$ProcessId,
    [ValidateSet('release', 'preview')][string]$Edition = 'release',
    [int]$GraceSeconds = 20,
    [int]$KillSeconds = 15,
    [int]$StuckSeconds = 0,
    [string]$ProcessName = 'Minecraft.Windows'
)
$ErrorActionPreference = 'Stop'

function Find-Target {
    $found = @(Get-Process -Name $ProcessName -ErrorAction SilentlyContinue)
    if ($ProcessId) { return @($found | Where-Object { $_.Id -eq $ProcessId }) }
    $other = if ($Edition -eq 'release') { 'Microsoft.MinecraftWindowsBeta_' } else { 'Microsoft.MinecraftUWP_' }
    return @($found | Where-Object { "$($_.Path)" -notlike "*$other*" })
}

function Write-StuckState($process) {
    $before = $process.PrivilegedProcessorTime
    Start-Sleep -Seconds 3
    $process.Refresh()
    $kernelMs = [int]($process.PrivilegedProcessorTime - $before).TotalMilliseconds
    "  kernel CPU in 3 s: $kernelMs ms, handles: $($process.HandleCount), working set: $([int]($process.WorkingSet64 / 1MB)) MB"
    foreach ($thread in $process.Threads) {
        $reason = if ($thread.ThreadState -eq 'Wait') { $thread.WaitReason } else { '-' }
        "  thread $($thread.Id): $($thread.ThreadState), wait reason $reason"
    }
}

$targets = Find-Target
if (-not $targets) {
    "$ProcessName is not running"
    exit 0
}

$result = 0
foreach ($process in $targets) {
    $id = $process.Id
    if (-not $process.HasExited -and $GraceSeconds -gt 0 -and $process.CloseMainWindow()) {
        [void]$process.WaitForExit($GraceSeconds * 1000)
    }
    if (-not $process.HasExited) {
        try { $process.Kill() } catch { "pid ${id}: $($_.Exception.Message)" }
    }
    if ($process.WaitForExit($KillSeconds * 1000)) {
        "pid $id is gone"
        continue
    }
    if (-not $process.HasExited) {
        "pid $id could not be ended; run this from an elevated PowerShell"
        $result = [Math]::Max($result, 1)
        continue
    }
    "pid $id is terminated (exit code $($process.ExitCode)), but the kernel has not released it"
    Write-StuckState $process
    if ($StuckSeconds -gt 0 -and $process.WaitForExit($StuckSeconds * 1000)) {
        "pid $id is gone"
        continue
    }
    $result = 2
}
exit $result
