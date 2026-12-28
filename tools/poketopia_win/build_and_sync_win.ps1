<#
.SYNOPSIS
Builds Windows-native mgba-poketopia (mGBA-Poketopia.exe) via local MSYS2 UCRT64 and syncs
portable runtime files, poketopia_assets, and pokeemerald.gba into D:\30_mgba-poketopia-win.

.DESCRIPTION
Keeps mgba-poketopia completely isolated from standard Windows mGBA by placing a
standalone portable.ini next to mGBA-Poketopia.exe. Sources are mirrored from WSL into
<OutDir>\10_build\src so CMake/Ninja runs on fast native NTFS instead of 9P.

.PARAMETER OutDir
Portable Windows output root (default: D:\30_mgba-poketopia-win).

.PARAMETER MsysRoot
Local MSYS2 installation root (default: C:\msys64).

.PARAMETER WslMgbaRepo
WSL path to mgba-poketopia repository (default: <WSL $HOME>/dev/mgba-poketopia).

.PARAMETER WslEmeraldRepo
WSL path to emerald-poketopia repository (default: <WSL $HOME>/dev/emerald-poketopia).

.PARAMETER WslAssetsDir
WSL path to built poketopia_assets directory (default: <WslMgbaRepo>/build/poketopia_assets).

.PARAMETER AssetsRomOnly
Skip C++ compilation and only refresh poketopia_assets\ and pokeemerald.gba.

.PARAMETER CleanBuild
Remove <OutDir>\10_build\out before configuring CMake.
#>
[CmdletBinding()]
param(
    [string]$OutDir = "D:\30_mgba-poketopia-win",
    [string]$MsysRoot = "C:\msys64",
    [string]$WslMgbaRepo = "",
    [string]$WslEmeraldRepo = "",
    [string]$WslAssetsDir = "",
    [switch]$AssetsRomOnly,
    [switch]$CleanBuild
)

Set-StrictMode -Version Latest
$ErrorActionPreference = "Stop"

# Verify target portable directory exists before building or copying artifacts.
if (-not (Test-Path -LiteralPath $OutDir)) {
    throw "Target directory does not exist: $OutDir (create with folder icon first)."
}

$BuildRoot = Join-Path $OutDir "10_build"
if (-not $AssetsRomOnly -and -not (Test-Path -LiteralPath $BuildRoot)) {
    throw "Build directory does not exist: $BuildRoot (create with folder icon first)."
}

$SrcMirror = Join-Path $BuildRoot "src"
$CmakeOut  = Join-Path $BuildRoot "out"

<#
.SYNOPSIS
Converts an absolute Windows drive path into its corresponding WSL /mnt/<drive>/... path.
#>
function Convert-ToWslPath([string]$WinPath) {
    $full = [System.IO.Path]::GetFullPath($WinPath)
    if ($full -match '^([A-Za-z]):\\(.*)$') {
        $drv = $Matches[1].ToLowerInvariant()
        $rest = $Matches[2] -replace '\\', '/'
        return "/mnt/$drv/$rest"
    }
    throw "Unsupported Windows path for WSL conversion: $WinPath"
}

if ([string]::IsNullOrWhiteSpace($WslMgbaRepo) -or [string]::IsNullOrWhiteSpace($WslEmeraldRepo)) {
    $wslHome = (wsl -e bash -lc 'printf %s "$HOME"').Trim()
    if ($LASTEXITCODE -ne 0 -or [string]::IsNullOrWhiteSpace($wslHome)) {
        throw "Failed to resolve WSL HOME directory."
    }
    if ([string]::IsNullOrWhiteSpace($WslMgbaRepo)) {
        $WslMgbaRepo = "$wslHome/dev/mgba-poketopia"
    }
    if ([string]::IsNullOrWhiteSpace($WslEmeraldRepo)) {
        $WslEmeraldRepo = "$wslHome/dev/emerald-poketopia"
    }
}

$WslOutDir    = Convert-ToWslPath $OutDir
$WslSrcMirror = Convert-ToWslPath $SrcMirror
if ([string]::IsNullOrWhiteSpace($WslAssetsDir)) {
    $WslAssetsDir = "$WslMgbaRepo/build/poketopia_assets"
}

if (-not $AssetsRomOnly) {
    $UcrtBin = Join-Path $MsysRoot "ucrt64\bin"
    $MsysBin = Join-Path $MsysRoot "usr\bin"
    if (-not (Test-Path -LiteralPath (Join-Path $UcrtBin "cmake.exe"))) {
        throw "MSYS2 UCRT64 cmake.exe not found under $UcrtBin."
    }

    Write-Host "[1/4] Mirroring mgba-poketopia sources from WSL to $SrcMirror ..." -ForegroundColor Cyan
    wsl -e bash -lc "set -euo pipefail; mkdir -p '$WslSrcMirror'; rsync -a --delete --exclude '.git' --exclude 'build' --exclude 'build-*' '$WslMgbaRepo/' '$WslSrcMirror/'"
    if ($LASTEXITCODE -ne 0) { throw "WSL source mirror failed with exit code $LASTEXITCODE." }

    if ($CleanBuild -and (Test-Path -LiteralPath $CmakeOut)) {
        Remove-Item -LiteralPath $CmakeOut -Recurse -Force
    }

    $env:MSYSTEM = "UCRT64"
    $env:PATH = "$UcrtBin;$MsysBin;" + $env:PATH

    Write-Host "[2/4] Configuring & building Windows-native mGBA-Poketopia.exe (MSYS2 UCRT64 Ninja) ..." -ForegroundColor Cyan
    & (Join-Path $UcrtBin "cmake.exe") `
        -S $SrcMirror `
        -B $CmakeOut `
        -G Ninja `
        -DCMAKE_BUILD_TYPE=Release `
        -DCMAKE_C_COMPILER="$UcrtBin\gcc.exe" `
        -DCMAKE_CXX_COMPILER="$UcrtBin\g++.exe" `
        -DBUILD_QT=ON `
        -DBUILD_SDL=ON `
        -DSDL_VERSION=2 `
        -DBUILD_LTO=OFF `
        -DBUILD_LIBRETRO=OFF `
        -DUSE_FREETYPE=ON `
        -DUSE_PNG=ON `
        -DUSE_LUA=ON `
        -DUSE_SQLITE3=ON `
        -DUSE_ZLIB=ON `
        -DUSE_LZMA=OFF `
        -DUSE_LIBZIP=OFF `
        -DUSE_FFMPEG=OFF `
        -DUSE_DISCORD_RPC=OFF `
        -DUSE_MINIZIP=OFF
    if ($LASTEXITCODE -ne 0) { throw "CMake configure failed ($LASTEXITCODE)." }

    $jobs = [Math]::Max(4, [Environment]::ProcessorCount)
    & (Join-Path $UcrtBin "cmake.exe") --build $CmakeOut --target mgba-qt -j $jobs
    if ($LASTEXITCODE -ne 0) { throw "Ninja build failed ($LASTEXITCODE)." }

    Write-Host "[3/4] Deploying mGBA-Poketopia.exe, libmgba.dll, MinGW & Qt6 runtime DLLs into $OutDir ..." -ForegroundColor Cyan
    $ExeBuilt = Join-Path $CmakeOut "mGBA.exe"
    if (-not (Test-Path -LiteralPath $ExeBuilt)) {
        $ExeBuilt = Join-Path $CmakeOut "qt\mgba-qt.exe"
    }
    $DllBuilt = Join-Path $CmakeOut "libmgba.dll"
    if (-not (Test-Path -LiteralPath $ExeBuilt)) { throw "Built executable missing: $ExeBuilt" }
    if (-not (Test-Path -LiteralPath $DllBuilt)) { throw "Built library missing: $DllBuilt" }

    $ExeDest = Join-Path $OutDir "mGBA-Poketopia.exe"
    Copy-Item -LiteralPath $ExeBuilt -Destination $ExeDest -Force
    Copy-Item -LiteralPath $DllBuilt -Destination (Join-Path $OutDir "libmgba.dll") -Force

    # Deploy all transitive UCRT64 DLL dependencies via ntldd, then Qt6 plugins via windeployqt6.
    # MSYS2 UCRT64 ships SDL2 via sdl2-compat, which dynamically loads SDL3.dll at runtime via LoadLibrary.
    $NtlddExe = Join-Path $UcrtBin "ntldd.exe"
    $dllSet = [System.Collections.Generic.HashSet[string]]::new([System.StringComparer]::OrdinalIgnoreCase)
    $scanTargets = [System.Collections.Generic.List[string]]::new()
    $scanTargets.Add($ExeDest)
    $scanTargets.Add((Join-Path $OutDir "libmgba.dll"))
    $Sdl3Dll = Join-Path $UcrtBin "SDL3.dll"
    if (Test-Path -LiteralPath $Sdl3Dll) {
        [void]$dllSet.Add($Sdl3Dll)
        $scanTargets.Add($Sdl3Dll)
    }
    $ntlddLines = & $NtlddExe -R $scanTargets
    if ($LASTEXITCODE -ne 0) { throw "ntldd DLL dependency scan failed ($LASTEXITCODE)." }
    foreach ($ln in $ntlddLines) {
        if ($ln -match '=>\s+([A-Za-z]:\\[^(\r\n]+?\.dll)\s+\(') {
            $dllPath = $Matches[1].Trim()
            if ($dllPath.StartsWith($MsysRoot, [System.StringComparison]::OrdinalIgnoreCase)) {
                [void]$dllSet.Add($dllPath)
            }
        }
    }
    foreach ($dllPath in $dllSet) {
        Copy-Item -LiteralPath $dllPath -Destination (Join-Path $OutDir (Split-Path $dllPath -Leaf)) -Force
    }

    $WinDeployQt = Join-Path $UcrtBin "windeployqt6.exe"
    if (-not (Test-Path -LiteralPath $WinDeployQt)) {
        $WinDeployQt = Join-Path $UcrtBin "windeployqt.exe"
    }
    & $WinDeployQt --release --no-compiler-runtime --no-opengl-sw --no-translations --dir $OutDir $ExeDest
    if ($LASTEXITCODE -ne 0) { throw "windeployqt6 failed ($LASTEXITCODE)." }

    # Also deploy any transitive UCRT64 DLLs required by Qt6 plugins (platforms/multimedia/imageformats).
    $pluginDlls = Get-ChildItem -LiteralPath $OutDir -Directory | Where-Object { $_.Name -notin @("10_build", "20_logs", "poketopia_assets") } | ForEach-Object {
        Get-ChildItem -LiteralPath $_.FullName -Recurse -Filter "*.dll" -ErrorAction SilentlyContinue
    }
    if ($pluginDlls) {
        $pLines = & $NtlddExe -R ($pluginDlls | ForEach-Object { $_.FullName })
        foreach ($ln in $pLines) {
            if ($ln -match '=>\s+([A-Za-z]:\\[^(\r\n]+?\.dll)\s+\(') {
                $dllPath = $Matches[1].Trim()
                if ($dllPath.StartsWith($MsysRoot, [System.StringComparison]::OrdinalIgnoreCase) -and $dllSet.Add($dllPath)) {
                    Copy-Item -LiteralPath $dllPath -Destination (Join-Path $OutDir (Split-Path $dllPath -Leaf)) -Force
                }
            }
        }
    }

    # Ensure portable.ini exists so settings/saves stay completely isolated from standard mGBA.
    $PortableIni = Join-Path $OutDir "portable.ini"
    if (-not (Test-Path -LiteralPath $PortableIni)) {
        Set-Content -LiteralPath $PortableIni -Value "" -NoNewline -Encoding ASCII
    }
}

Write-Host "[4/4] Syncing poketopia_assets and latest pokeemerald.gba from WSL ..." -ForegroundColor Cyan
wsl -e bash -lc "set -euo pipefail
mkdir -p '$WslOutDir/poketopia_assets'
rsync -a --delete '$WslAssetsDir/' '$WslOutDir/poketopia_assets/'
cp -f '$WslEmeraldRepo/pokeemerald.gba' '$WslOutDir/pokeemerald.gba'
cmp -s '$WslEmeraldRepo/pokeemerald.gba' '$WslOutDir/pokeemerald.gba'
"
if ($LASTEXITCODE -ne 0) { throw "WSL asset/ROM sync failed ($LASTEXITCODE)." }

# Copy this sync script + play-log launcher + log checker into OutDir (skip self-copy when invoked in place).
$ScriptDir = Split-Path -Parent $PSCommandPath
$SyncDest = Join-Path $OutDir "sync-poketopia-win.ps1"
if ([System.IO.Path]::GetFullPath($PSCommandPath) -ne [System.IO.Path]::GetFullPath($SyncDest)) {
    Copy-Item -LiteralPath $PSCommandPath -Destination $SyncDest -Force
}

foreach ($helperName in @("launch-poketopia.ps1", "check-poketopia-logs.ps1")) {
    $srcHelper = Join-Path $ScriptDir $helperName
    $dstHelper = Join-Path $OutDir $helperName
    if ((Test-Path -LiteralPath $srcHelper -PathType Leaf) -and
        ([System.IO.Path]::GetFullPath($srcHelper) -ne [System.IO.Path]::GetFullPath($dstHelper))) {
        Copy-Item -LiteralPath $srcHelper -Destination $dstHelper -Force
    }
}

$LauncherCmd = Join-Path $OutDir "Launch-Poketopia.cmd"
$LauncherBody = @"
@echo off
cd /d "%~dp0"
where pwsh.exe >nul 2>&1
if %ERRORLEVEL%==0 (
    pwsh.exe -NoProfile -ExecutionPolicy Bypass -File "%~dp0launch-poketopia.ps1" %*
) else (
    powershell.exe -NoProfile -ExecutionPolicy Bypass -File "%~dp0launch-poketopia.ps1" %*
)
"@
Set-Content -LiteralPath $LauncherCmd -Value $LauncherBody -Encoding ASCII

$CheckLogsCmd = Join-Path $OutDir "Check-Logs.cmd"
$CheckLogsBody = @"
@echo off
cd /d "%~dp0"
where pwsh.exe >nul 2>&1
if %ERRORLEVEL%==0 (
    pwsh.exe -NoProfile -ExecutionPolicy Bypass -File "%~dp0check-poketopia-logs.ps1" %*
) else (
    powershell.exe -NoProfile -ExecutionPolicy Bypass -File "%~dp0check-poketopia-logs.ps1" %*
)
pause
"@
Set-Content -LiteralPath $CheckLogsCmd -Value $CheckLogsBody -Encoding ASCII

Write-Host "DONE -> $OutDir\mGBA-Poketopia.exe (portable.ini + poketopia_assets + pokeemerald.gba + play logger ready)" -ForegroundColor Green
