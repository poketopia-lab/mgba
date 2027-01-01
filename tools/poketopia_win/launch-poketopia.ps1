<#
.SYNOPSIS
Launches mGBA-Poketopia.exe with automatic per-session diagnostic JSONL play logging.

.DESCRIPTION
Sets POKE_PLAY_LOG_PATH to <AppDir>\20_logs\play-YYYYMMDD-HHMMSS.jsonl and
POKE_BATTLE_LOG_PATH to <AppDir>\20_logs\battle-YYYYMMDD-HHMMSS.jsonl before starting
mGBA-Poketopia.exe, rotates older play and battle logs beyond KeepLogs, and exits
immediately so the terminal does not stay open while playing.
Battle log files are lazily created on the first battle event of a session.

.PARAMETER RomPath
Path to the GBA ROM to boot (default: <AppDir>\pokeemerald.gba).

.PARAMETER LogDir
Directory where play-*.jsonl and battle-*.jsonl session logs are written (default: <AppDir>\20_logs).

.PARAMETER KeepLogs
Maximum number of play-*.jsonl and battle-*.jsonl files (each) to retain in LogDir (default: 20).

.PARAMETER NoLog
Launch without setting POKE_PLAY_LOG_PATH or POKE_BATTLE_LOG_PATH.

.PARAMETER Wait
Wait for mGBA-Poketopia.exe to exit instead of returning immediately.
#>
[CmdletBinding()]
param(
    [string]$RomPath = "",
    [string]$LogDir = "",
    [int]$KeepLogs = 20,
    [switch]$NoLog,
    [switch]$Wait
)

Set-StrictMode -Version Latest
$ErrorActionPreference = "Stop"

$AppDir = Split-Path -Parent $MyInvocation.MyCommand.Path
$ExePath = Join-Path $AppDir "mGBA-Poketopia.exe"
if ([string]::IsNullOrWhiteSpace($RomPath)) {
    $RomPath = Join-Path $AppDir "pokeemerald.gba"
}
if ([string]::IsNullOrWhiteSpace($LogDir)) {
    $LogDir = Join-Path $AppDir "20_logs"
}

# Verify executable and ROM exist before spawning the emulator.
if (-not (Test-Path -LiteralPath $ExePath -PathType Leaf)) {
    throw "mGBA-Poketopia.exe not found: $ExePath"
}
if (-not (Test-Path -LiteralPath $RomPath -PathType Leaf)) {
    throw "ROM file not found: $RomPath"
}

$prevLogEnv = $env:POKE_PLAY_LOG_PATH
$prevBattleLogEnv = $env:POKE_BATTLE_LOG_PATH
try {
    if ($NoLog) {
        Remove-Item Env:POKE_PLAY_LOG_PATH -ErrorAction SilentlyContinue
        Remove-Item Env:POKE_BATTLE_LOG_PATH -ErrorAction SilentlyContinue
    } else {
        # Keep folder-icon management strict: require pre-created LogDir or fall back cleanly.
        if (-not (Test-Path -LiteralPath $LogDir -PathType Container)) {
            throw "Log directory does not exist: $LogDir (create with folder icon first)."
        }

        # Prune oldest session logs per stream so only the newest (KeepLogs - 1) remain before creating a new one.
        if ($KeepLogs -gt 0) {
            foreach ($pattern in @("play-*.jsonl", "battle-*.jsonl")) {
                $existing = @(Get-ChildItem -LiteralPath $LogDir -Filter $pattern -File -ErrorAction SilentlyContinue |
                    Sort-Object LastWriteTime -Descending)
                if ($existing.Count -ge $KeepLogs) {
                    $existing | Select-Object -Skip ($KeepLogs - 1) | Remove-Item -Force -ErrorAction SilentlyContinue
                }
            }
        }

        $stamp = Get-Date -Format "yyyyMMdd-HHmmss"
        $logFile = Join-Path $LogDir "play-$stamp.jsonl"
        $battleLogFile = Join-Path $LogDir "battle-$stamp.jsonl"
        $env:POKE_PLAY_LOG_PATH = $logFile
        $env:POKE_BATTLE_LOG_PATH = $battleLogFile
        Write-Host "Play log   -> $logFile" -ForegroundColor Cyan
        Write-Host "Battle log -> $battleLogFile (created on first battle)" -ForegroundColor Cyan
    }

    $procParams = @{
        FilePath         = $ExePath
        ArgumentList     = @($RomPath)
        WorkingDirectory = $AppDir
    }
    if ($Wait) {
        $procParams["Wait"] = $true
    }
    Start-Process @procParams
} finally {
    # Restore caller shell environment after child process inherits log path variables.
    if ($null -eq $prevLogEnv) {
        Remove-Item Env:POKE_PLAY_LOG_PATH -ErrorAction SilentlyContinue
    } else {
        $env:POKE_PLAY_LOG_PATH = $prevLogEnv
    }
    if ($null -eq $prevBattleLogEnv) {
        Remove-Item Env:POKE_BATTLE_LOG_PATH -ErrorAction SilentlyContinue
    } else {
        $env:POKE_BATTLE_LOG_PATH = $prevBattleLogEnv
    }
}
