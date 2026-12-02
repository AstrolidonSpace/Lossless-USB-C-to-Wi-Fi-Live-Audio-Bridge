<#
.SYNOPSIS
    PlatformIO ESP-IDF build/flash wrapper that bypasses Windows whitespace
    and OneDrive file-locking issues.

.EXAMPLE
    .\build_pio.ps1
    .\build_pio.ps1 -Env seeed_xiao_esp32s3
    .\build_pio.ps1 -Target upload
    .\build_pio.ps1 -Target upload,monitor
    .\build_pio.ps1 -Target menuconfig
#>
param(
    [ValidateSet("esp32-s3-devkitc-1", "seeed_xiao_esp32s3")]
    [string]$Env = "esp32-s3-devkitc-1",
    [string[]]$Target = @(),
    [string]$Port = ""
)

$ErrorActionPreference = "Stop"

$PioExe = Get-Command pio -ErrorAction SilentlyContinue | Select-Object -ExpandProperty Source
if (-not $PioExe) {
    $DefaultPio = Join-Path $env:USERPROFILE ".platformio\penv\Scripts\pio.exe"
    if (Test-Path $DefaultPio) {
        $PioExe = $DefaultPio
    } else {
        throw "PlatformIO CLI ('pio') not found in PATH or $DefaultPio"
    }
}

$RepoRoot = (Resolve-Path (Join-Path $PSScriptRoot "..")).Path
$BuildDir = Join-Path $env:LOCALAPPDATA "pio_builds\esp32s3_audio_bridge"
New-Item -ItemType Directory -Force -Path $BuildDir | Out-Null

# Pick an unused drive letter (Z..M) for a space-free virtual root
$UsedLetters = (Get-PSDrive -PSProvider FileSystem).Name
$DriveLetter = ([char[]]([char]'Z'..[char]'M') | Where-Object { $UsedLetters -notcontains $_ } | Select-Object -First 1)
if (-not $DriveLetter) {
    throw "No free drive letter available between M: and Z: for subst."
}
$Drive = "${DriveLetter}:"

try {
    & subst $Drive $RepoRoot
    if ($LASTEXITCODE -ne 0) {
        throw "Failed to map $Drive to $RepoRoot"
    }

    $env:PLATFORMIO_BUILD_DIR = $BuildDir
    $ArgsList = @("run", "-d", "$Drive\firmware", "-e", $Env)
    foreach ($t in ($Target | ForEach-Object { $_ -split "," })) {
        $trimmed = $t.Trim()
        if ($trimmed) {
            $ArgsList += @("-t", $trimmed)
        }
    }
    if ($Port) {
        $ArgsList += @("-p", $Port)
    }

    Write-Host "Building with PlatformIO ($Env) via $Drive (build_dir: $BuildDir)..." -ForegroundColor Cyan
    & $PioExe @ArgsList
    exit $LASTEXITCODE
}
finally {
    & subst $Drive /D 2>$null
}
