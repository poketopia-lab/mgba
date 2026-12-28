<#
.SYNOPSIS
Inspects Poketopia real-play diagnostic JSONL logs and highlights warnings, rejections, and screen flow.

.DESCRIPTION
Reads the latest (or specified) play-*.jsonl file in <AppDir>\20_logs, parses every line,
summarizes session metadata and screen transitions, lists every warn/error event with
preceding context lines, and displays the most recent timeline entries.

.PARAMETER Path
Specific .jsonl log file to inspect. Defaults to the newest play-*.jsonl in LogDir.

.PARAMETER LogDir
Directory containing play-*.jsonl files (default: <AppDir>\20_logs).

.PARAMETER Tail
Number of most recent events to print in the timeline section (default: 20).

.PARAMETER ErrorsOnly
Print only session header and warn/error events with context (omit recent timeline).

.PARAMETER List
List available play-*.jsonl logs with line counts and warn/error totals, then exit.

.PARAMETER Json
Emit a machine-readable JSON summary instead of formatted console text.

.PARAMETER FailOnError
Exit with code 2 when any error-level event or malformed JSON line is detected.
#>
[CmdletBinding()]
param(
    [string]$Path = "",
    [string]$LogDir = "",
    [int]$Tail = 20,
    [switch]$ErrorsOnly,
    [switch]$List,
    [switch]$Json,
    [switch]$FailOnError
)

Set-StrictMode -Version Latest
$ErrorActionPreference = "Stop"

$AppDir = Split-Path -Parent $MyInvocation.MyCommand.Path
if ([string]::IsNullOrWhiteSpace($LogDir)) {
    $LogDir = Join-Path $AppDir "20_logs"
}

function Format-EventDetail([pscustomobject]$ev) {
    $parts = [System.Collections.Generic.List[string]]::new()
    $skip = @("ts", "frame", "level", "event")
    foreach ($p in $ev.PSObject.Properties) {
        if ($p.Name -in $skip) { continue }
        $val = $p.Value
        if ($val -is [System.Array]) {
            $valStr = "[" + (($val | ForEach-Object { "$_" }) -join ",") + "]"
        } else {
            $valStr = "$val"
        }
        if (-not [string]::IsNullOrEmpty($valStr)) {
            $parts.Add("$($p.Name)=$valStr")
        }
    }
    return ($parts -join " ")
}

if ($List) {
    if (-not (Test-Path -LiteralPath $LogDir -PathType Container)) {
        Write-Host "No log directory found: $LogDir" -ForegroundColor Yellow
        exit 0
    }
    $files = @(Get-ChildItem -LiteralPath $LogDir -Filter "play-*.jsonl" -File | Sort-Object LastWriteTime -Descending)
    if ($files.Count -eq 0) {
        Write-Host "No play-*.jsonl logs found in $LogDir" -ForegroundColor Yellow
        exit 0
    }
    $rows = foreach ($f in $files) {
        $lines = @(Get-Content -LiteralPath $f.FullName -Encoding UTF8 -ErrorAction SilentlyContinue | Where-Object { $_.Trim().Length -gt 0 })
        $warns = 0; $errs = 0
        foreach ($ln in $lines) {
            try {
                $obj = $ln | ConvertFrom-Json
                if ($obj.level -eq "warn") { $warns++ }
                elseif ($obj.level -eq "error") { $errs++ }
            } catch {
                $errs++
            }
        }
        [pscustomobject]@{
            File   = $f.Name
            Updated = $f.LastWriteTime.ToString("yyyy-MM-dd HH:mm:ss")
            Events = $lines.Count
            Warn   = $warns
            Error  = $errs
            Bytes  = $f.Length
        }
    }
    if ($Json) {
        $rows | ConvertTo-Json -Depth 4
    } else {
        $rows | Format-Table -AutoSize
    }
    exit 0
}

if ([string]::IsNullOrWhiteSpace($Path)) {
    if (-not (Test-Path -LiteralPath $LogDir -PathType Container)) {
        throw "Log directory not found: $LogDir"
    }
    $latest = Get-ChildItem -LiteralPath $LogDir -Filter "play-*.jsonl" -File |
        Sort-Object LastWriteTime -Descending |
        Select-Object -First 1
    if ($null -eq $latest) {
        Write-Host "No play-*.jsonl logs found in $LogDir yet. Launch via Launch-Poketopia.cmd first." -ForegroundColor Yellow
        exit 0
    }
    $Path = $latest.FullName
}

if (-not (Test-Path -LiteralPath $Path -PathType Leaf)) {
    throw "Log file not found: $Path"
}

$rawLines = @(Get-Content -LiteralPath $Path -Encoding UTF8 | Where-Object { $_.Trim().Length -gt 0 })
$events = [System.Collections.Generic.List[pscustomobject]]::new()
$malformed = [System.Collections.Generic.List[string]]::new()

for ($i = 0; $i -lt $rawLines.Count; $i++) {
    $ln = $rawLines[$i]
    try {
        $obj = $ln | ConvertFrom-Json
        $events.Add($obj)
    } catch {
        $malformed.Add("line $($i + 1): $ln")
    }
}

$warnIndices = [System.Collections.Generic.List[int]]::new()
$errorIndices = [System.Collections.Generic.List[int]]::new()
$screens = [System.Collections.Generic.List[string]]::new()

for ($i = 0; $i -lt $events.Count; $i++) {
    $ev = $events[$i]
    if ($ev.level -eq "warn") { $warnIndices.Add($i) }
    elseif ($ev.level -eq "error") { $errorIndices.Add($i) }
    if ($ev.event -eq "screen") {
        $screens.Add("$($ev.to)")
    }
}

$startTs = if ($events.Count -gt 0) { $events[0].ts } else { "-" }
$endTs = if ($events.Count -gt 0) { $events[$events.Count - 1].ts } else { "-" }
$hasEnd = ($events.Count -gt 0 -and $events[$events.Count - 1].event -eq "session_end")

if ($Json) {
    $issueEvents = @()
    foreach ($idx in (@($warnIndices) + @($errorIndices) | Sort-Object -Unique)) {
        $issueEvents += $events[$idx]
    }
    $summary = [ordered]@{
        file          = $Path
        startTs       = $startTs
        endTs         = $endTs
        cleanShutdown = $hasEnd
        totalEvents   = $events.Count
        warnCount     = $warnIndices.Count
        errorCount    = $errorIndices.Count + $malformed.Count
        malformed     = @($malformed)
        screenFlow    = @($screens | Select-Object -Last 20)
        issues        = $issueEvents
        recent        = @($events | Select-Object -Last ([Math]::Max(1, $Tail)))
    }
    $summary | ConvertTo-Json -Depth 6
    if ($FailOnError -and ($errorIndices.Count + $malformed.Count) -gt 0) {
        exit 2
    }
    exit 0
}

Write-Host "=== Poketopia Play Log Summary ===" -ForegroundColor Cyan
Write-Host "File     : $Path"
Write-Host "Session  : $startTs -> $endTs (cleanEnd=$hasEnd)"
Write-Host "Counts   : total=$($events.Count)  warn=$($warnIndices.Count)  error=$($errorIndices.Count)  malformed=$($malformed.Count)"
if ($screens.Count -gt 0) {
    $flowTail = @($screens | Select-Object -Last 16) -join " -> "
    Write-Host "Screens  : $flowTail"
}

if ($malformed.Count -gt 0) {
    Write-Host "`n--- Malformed JSON lines ($($malformed.Count)) ---" -ForegroundColor Red
    foreach ($m in $malformed) { Write-Host "  $m" -ForegroundColor Red }
}

$issueIndices = @(@($warnIndices) + @($errorIndices) | Sort-Object -Unique)
if ($issueIndices.Count -gt 0) {
    Write-Host "`n--- Warnings / Errors ($($issueIndices.Count)) ---" -ForegroundColor Yellow
    foreach ($idx in $issueIndices) {
        $ctxStart = [Math]::Max(0, $idx - 3)
        for ($c = $ctxStart; $c -lt $idx; $c++) {
            $ce = $events[$c]
            Write-Host ("  ctx  [{0} f={1}] {2}: {3}" -f $ce.ts, $ce.frame, $ce.event, (Format-EventDetail $ce)) -ForegroundColor DarkGray
        }
        $ie = $events[$idx]
        $col = if ($ie.level -eq "error") { "Red" } else { "Yellow" }
        Write-Host ("  {0,-4} [{1} f={2}] {3}: {4}" -f $ie.level.ToUpper(), $ie.ts, $ie.frame, $ie.event, (Format-EventDetail $ie)) -ForegroundColor $col
    }
} else {
    Write-Host "`nNo warnings or errors recorded in this session." -ForegroundColor Green
}

if (-not $ErrorsOnly -and $events.Count -gt 0) {
    $showCount = [Math]::Min($events.Count, [Math]::Max(1, $Tail))
    Write-Host "`n--- Recent $showCount Events ---" -ForegroundColor Cyan
    foreach ($ev in ($events | Select-Object -Last $showCount)) {
        $col = switch ($ev.level) {
            "error" { "Red" }
            "warn"  { "Yellow" }
            default { "Gray" }
        }
        Write-Host ("  [{0} f={1,-6}] {2,-30} {3}" -f $ev.ts, $ev.frame, $ev.event, (Format-EventDetail $ev)) -ForegroundColor $col
    }
}

if ($FailOnError -and ($errorIndices.Count + $malformed.Count) -gt 0) {
    exit 2
}
