<#
.SYNOPSIS
Inspects Poketopia real-play diagnostic JSONL logs (play-*.jsonl) or dedicated battle JSONL logs (battle-*.jsonl).

.DESCRIPTION
Reads the latest (or specified) play-*.jsonl (or battle-*.jsonl when -BattleLog is set)
in <AppDir>\20_logs, parses every line, summarizes session metadata and screen flow or
battle RNG/status statistics, lists every warn/error event with preceding context lines,
and displays the most recent timeline entries.

.PARAMETER Path
Specific .jsonl log file to inspect. Defaults to the newest play-*.jsonl (or battle-*.jsonl with -BattleLog) in LogDir.

.PARAMETER LogDir
Directory containing play-*.jsonl / battle-*.jsonl files (default: <AppDir>\20_logs).

.PARAMETER BattleLog
Inspect dedicated battle-*.jsonl logs (with battle RNG/status roll statistics) instead of play-*.jsonl.

.PARAMETER Tail
Number of most recent events to print in the timeline section (default: 20).

.PARAMETER ErrorsOnly
Print only session header and warn/error events with context (omit recent timeline).

.PARAMETER List
List available logs matching the selected stream with line counts and warn/error totals, then exit.

.PARAMETER Json
Emit a machine-readable JSON summary instead of formatted console text.

.PARAMETER FailOnError
Exit with code 2 when any error-level event or malformed JSON line is detected.
#>
[CmdletBinding()]
param(
    [string]$Path = "",
    [string]$LogDir = "",
    [switch]$BattleLog,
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
$logGlob = if ($BattleLog) { "battle-*.jsonl" } else { "play-*.jsonl" }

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
    $files = @(Get-ChildItem -LiteralPath $LogDir -Filter $logGlob -File | Sort-Object LastWriteTime -Descending)
    if ($files.Count -eq 0) {
        Write-Host "No $logGlob logs found in $LogDir" -ForegroundColor Yellow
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
    $latest = Get-ChildItem -LiteralPath $LogDir -Filter $logGlob -File |
        Sort-Object LastWriteTime -Descending |
        Select-Object -First 1
    if ($null -eq $latest) {
        Write-Host "No $logGlob logs found in $LogDir yet. Launch via Launch-Poketopia.cmd first." -ForegroundColor Yellow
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
$battleIds = New-Object 'System.Collections.Generic.HashSet[int]'
$battleStats = [ordered]@{
    battles                  = 0
    battleMsgs               = 0
    confusionSetTotal        = 0
    confusionSetBerserk      = 0
    confusionSetPermanent    = 0
    confusionRollChecks      = 0
    confusionSelfHits        = 0
    confusionSnappedOut      = 0
    paralysisRollChecks      = 0
    paralysisFullPara        = 0
    freezeRollChecks         = 0
    freezeThaws              = 0
    freezeForcedCapThaws     = 0
    sleepSetTotal            = 0
    sleepTurnCounts          = [ordered]@{}
}

for ($i = 0; $i -lt $events.Count; $i++) {
    $ev = $events[$i]
    if ($ev.level -eq "warn") { $warnIndices.Add($i) }
    elseif ($ev.level -eq "error") { $errorIndices.Add($i) }
    if ($ev.event -eq "screen") {
        $screens.Add("$($ev.to)")
    }
    if ($null -ne $ev.PSObject.Properties["battleId"] -and [int]$ev.battleId -gt 0) {
        [void]$battleIds.Add([int]$ev.battleId)
    }
    switch ($ev.event) {
        "battle_msg" { $battleStats.battleMsgs++ }
        "battle_confusion_set" {
            $battleStats.confusionSetTotal++
            if ($ev.source -eq "berserk_gene") { $battleStats.confusionSetBerserk++ }
            if ([int]$ev.isPermanent -ne 0) { $battleStats.confusionSetPermanent++ }
        }
        "battle_confusion_roll" {
            if ([int]$ev.snappedOut -ne 0) {
                $battleStats.confusionSnappedOut++
            } else {
                $battleStats.confusionRollChecks++
                if ([int]$ev.didSelfHit -ne 0) { $battleStats.confusionSelfHits++ }
            }
        }
        "battle_paralysis_roll" {
            $battleStats.paralysisRollChecks++
            if ([int]$ev.fullyParalyzed -ne 0) { $battleStats.paralysisFullPara++ }
        }
        "battle_freeze_roll" {
            $battleStats.freezeRollChecks++
            if ([int]$ev.didThaw -ne 0) {
                $battleStats.freezeThaws++
                if ([int]$ev.forcedCap -ne 0) { $battleStats.freezeForcedCapThaws++ }
            }
        }
        "battle_sleep_set" {
            $battleStats.sleepSetTotal++
            $k = "$($ev.sleepTurns)"
            if (-not $battleStats.sleepTurnCounts.Contains($k)) { $battleStats.sleepTurnCounts[$k] = 0 }
            $battleStats.sleepTurnCounts[$k]++
        }
    }
}
$battleStats.battles = $battleIds.Count
$isBattleStream = $BattleLog -or ($events.Count -gt 0 -and $events[0].event -eq "battle_session_start")

$startTs = if ($events.Count -gt 0) { $events[0].ts } else { "-" }
$endTs = if ($events.Count -gt 0) { $events[$events.Count - 1].ts } else { "-" }
$hasEnd = ($events.Count -gt 0 -and ($events[$events.Count - 1].event -eq "session_end" -or $events[$events.Count - 1].event -eq "battle_session_end"))

if ($Json) {
    $issueEvents = @()
    foreach ($idx in (@($warnIndices) + @($errorIndices) | Sort-Object -Unique)) {
        $issueEvents += $events[$idx]
    }
    $summary = [ordered]@{
        file          = $Path
        stream        = if ($isBattleStream) { "battle" } else { "play" }
        startTs       = $startTs
        endTs         = $endTs
        cleanShutdown = $hasEnd
        totalEvents   = $events.Count
        warnCount     = $warnIndices.Count
        errorCount    = $errorIndices.Count + $malformed.Count
        malformed     = @($malformed)
        screenFlow    = @($screens | Select-Object -Last 20)
        battleStats   = if ($isBattleStream) { $battleStats } else { $null }
        issues        = $issueEvents
        recent        = @($events | Select-Object -Last ([Math]::Max(1, $Tail)))
    }
    $summary | ConvertTo-Json -Depth 6
    if ($FailOnError -and ($errorIndices.Count + $malformed.Count) -gt 0) {
        exit 2
    }
    exit 0
}

$title = if ($isBattleStream) { "=== Poketopia Battle Log Summary ===" } else { "=== Poketopia Play Log Summary ===" }
Write-Host $title -ForegroundColor Cyan
Write-Host "File     : $Path"
Write-Host "Session  : $startTs -> $endTs (cleanEnd=$hasEnd)"
Write-Host "Counts   : total=$($events.Count)  warn=$($warnIndices.Count)  error=$($errorIndices.Count)  malformed=$($malformed.Count)"
if ($isBattleStream) {
    $confRate = if ($battleStats.confusionRollChecks -gt 0) { "{0:P1}" -f ($battleStats.confusionSelfHits / $battleStats.confusionRollChecks) } else { "-" }
    $paraRate = if ($battleStats.paralysisRollChecks -gt 0) { "{0:P1}" -f ($battleStats.paralysisFullPara / $battleStats.paralysisRollChecks) } else { "-" }
    $frzRate  = if ($battleStats.freezeRollChecks -gt 0) { "{0:P1}" -f ($battleStats.freezeThaws / $battleStats.freezeRollChecks) } else { "-" }
    Write-Host ("Battles  : {0}  msgs={1}" -f $battleStats.battles, $battleStats.battleMsgs)
    Write-Host ("Confusion: selfHit={0}/{1} ({2})  snappedOut={3}  set={4} (berserk={5}, perm={6})" -f `
        $battleStats.confusionSelfHits, $battleStats.confusionRollChecks, $confRate, $battleStats.confusionSnappedOut,
        $battleStats.confusionSetTotal, $battleStats.confusionSetBerserk, $battleStats.confusionSetPermanent)
    Write-Host ("Paralysis: fullPara={0}/{1} ({2})" -f $battleStats.paralysisFullPara, $battleStats.paralysisRollChecks, $paraRate)
    Write-Host ("Freeze   : thaw={0}/{1} ({2}, cap={3})" -f $battleStats.freezeThaws, $battleStats.freezeRollChecks, $frzRate, $battleStats.freezeForcedCapThaws)
    $sleepDist = ($battleStats.sleepTurnCounts.GetEnumerator() | ForEach-Object { "$($_.Key)t=$($_.Value)" }) -join ", "
    Write-Host ("Sleep    : set={0} ({1})" -f $battleStats.sleepSetTotal, $(if ($sleepDist) { $sleepDist } else { "-" }))
} elseif ($screens.Count -gt 0) {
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
