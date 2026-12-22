[CmdletBinding()]
param(
    [Parameter(Mandatory)]
    [ValidateSet('Setup','Identify','Backup','Build','Flash','Monitor','Configure','Smoke','Restore')]
    [string]$Action,
    [string]$Port,
    [string]$Manifest,
    [string]$MonitorLog,
    [switch]$ConfirmRestore
)

$ErrorActionPreference = 'Stop'
$Repo = Split-Path -Parent $PSScriptRoot
$ToolRoot = Join-Path $env:LOCALAPPDATA 'DeskBot-R01'
$Cli = Join-Path $ToolRoot 'arduino-cli/arduino-cli.exe'
$Python = Join-Path $ToolRoot 'venv/Scripts/python.exe'
$Vendor = Join-Path $ToolRoot 'waveshare'
$VendorCommit = '54816190c194c3a9cf612f85063899c89b18a776'
$Libraries = Join-Path $Vendor 'examples/arduino/libraries'
$Index = 'https://espressif.github.io/arduino-esp32/package_esp32_index.json'
$Fqbn = 'esp32:esp32:esp32s3:FlashSize=16M,PartitionScheme=app3M_fat9M_16MB,PSRAM=opi,CDCOnBoot=cdc'
$Build = Join-Path $Repo 'build/r01'
$env:ARDUINO_DIRECTORIES_DATA = Join-Path $Repo 'build/r01-tools/arduino-data'
$env:ARDUINO_DIRECTORIES_DOWNLOADS = Join-Path $env:ARDUINO_DIRECTORIES_DATA 'staging'

function Invoke-Checked([string]$Exe, [string[]]$Arguments) {
    & $Exe @Arguments
    if ($LASTEXITCODE -ne 0) { throw "Command failed ($LASTEXITCODE): $Exe" }
}

function Find-Board {
    $devices = @(Get-CimInstance Win32_SerialPort | Where-Object PNPDeviceID -Match 'VID_303A&PID_1001')
    if ($devices.Count -ne 1) { throw "Expected one Espressif USB Serial/JTAG device, found $($devices.Count)." }
    if ($Port -and $Port -ne $devices[0].DeviceID) { throw "Requested port $Port differs from $($devices[0].DeviceID)." }
    $devices[0].DeviceID
}

function Invoke-Esp([string[]]$Arguments) {
    Invoke-Checked $Python (@('-m','esptool','--chip','esp32s3','--port',$Target) + $Arguments)
}

function Get-BoardIdentity([switch]$StayInRom) {
    $arguments = @()
    if ($StayInRom) { $arguments += @('--after','no-reset-stub') }
    $log = Invoke-Esp ($arguments + 'flash-id') | Out-String
    $mac = [regex]::Match($log, '(?im)^\s*MAC:\s*([0-9a-f:]{17})\s*$').Groups[1].Value.ToLowerInvariant()
    if (-not $mac -or $log -notmatch 'Detected flash size:\s*16MB') { throw 'Expected an ESP32-S3 with 16 MB flash and readable MAC.' }
    return $mac
}

function Read-FactoryManifest {
    if (-not $Manifest) { throw 'Specify -Manifest with the verified factory backup manifest path.' }
    $manifestPath = (Resolve-Path -LiteralPath $Manifest).Path
    $record = Get-Content -LiteralPath $manifestPath -Raw | ConvertFrom-Json
    if ($record.size -ne 16777216 -or $record.sha256 -ne $record.repeatSha256) { throw 'Expected two identical full flash reads.' }
    $folder = Split-Path -Parent $manifestPath
    foreach ($name in @('factory.bin','factory-repeat.bin')) {
        $file = Join-Path $folder $name
        if ((Get-Item -LiteralPath $file).Length -ne $record.size -or (Get-FileHash -LiteralPath $file -Algorithm SHA256).Hash -ne $record.sha256) {
            throw "Factory backup length or checksum mismatch: $name"
        }
    }
    $mac = Get-BoardIdentity
    if ($mac -ne $record.mac) { throw 'Connected board does not match the factory backup.' }
    return (Join-Path $folder 'factory.bin')
}

if ($Action -eq 'Setup') {
    New-Item -ItemType Directory -Path $ToolRoot -Force | Out-Null
    if (-not (Test-Path -LiteralPath $Cli)) {
        $Archive = Join-Path $ToolRoot 'arduino-cli-1.5.1.zip'
        Invoke-Checked curl.exe @('-fL','--retry','3','https://downloads.arduino.cc/arduino-cli/arduino-cli_1.5.1_Windows_64bit.zip','-o',$Archive)
        Expand-Archive -LiteralPath $Archive -DestinationPath (Split-Path -Parent $Cli) -Force
    }
    Invoke-Checked $Cli @('version')
    Invoke-Checked $Cli @('core','update-index','--additional-urls',$Index)
    Invoke-Checked $Cli @('core','install','esp32:esp32@3.3.10','--additional-urls',$Index)
    if (-not (Test-Path -LiteralPath "$Vendor/.git")) {
        Invoke-Checked git @('clone','--filter=blob:none','--no-checkout','https://github.com/waveshareteam/ESP32-S3-Touch-AMOLED-1.75.git',$Vendor)
    }
    Invoke-Checked git @('-C',$Vendor,'sparse-checkout','set','examples/arduino/libraries')
    Invoke-Checked git @('-C',$Vendor,'checkout','--detach',$VendorCommit)
    if (-not (Test-Path -LiteralPath $Python)) {
        Invoke-Checked python @('-m','venv',(Join-Path $ToolRoot 'venv'))
    }
    Invoke-Checked $Python @('-m','pip','--disable-pip-version-check','install','--timeout','60','--retries','5','esptool==5.2.0','pyserial==3.5')
    return
}

if ($Action -eq 'Build') {
    if (-not (Test-Path -LiteralPath $Libraries)) { throw 'Missing Waveshare libraries. Run Setup.' }
    Push-Location $Repo
    try {
        foreach ($sketch in @('face_loop','deskbot_r01')) {
            $output = Join-Path $Build $sketch
            New-Item -ItemType Directory -Path $output -Force | Out-Null
            Invoke-Checked $Cli @('compile','--fqbn',$Fqbn,'--libraries',$Libraries,'--output-dir',$output,"firmware/$sketch")
        }
        Get-FileHash -LiteralPath (Join-Path $Build 'deskbot_r01/deskbot_r01.ino.bin') -Algorithm SHA256
    } finally { Pop-Location }
    return
}

$Target = Find-Board
switch ($Action) {
    'Identify' { Invoke-Esp @('flash-id') }
    'Backup' {
        $mac = Get-BoardIdentity -StayInRom
        $folder = Join-Path $ToolRoot ('factory/' + (Get-Date -Format 'yyyyMMdd-HHmmss-fff'))
        Invoke-Checked $Python @((Join-Path $PSScriptRoot 'factory_backup.py'),$Target,$mac,$folder)
    }
    'Flash' {
        $null = Read-FactoryManifest
        $output = Join-Path $Build 'deskbot_r01'
        $app = Join-Path $output 'deskbot_r01.ino.bin'
        if (-not (Test-Path -LiteralPath $app)) { throw 'Build the integrated firmware first.' }
        Invoke-Checked $Cli @('upload','--fqbn',$Fqbn,'--port',$Target,'--input-dir',$output,(Join-Path $Repo 'firmware/deskbot_r01'))
    }
    'Restore' {
        if (-not $ConfirmRestore) { throw 'This restores the original full flash. Explicitly pass -ConfirmRestore.' }
        $image = Read-FactoryManifest
        Invoke-Esp @('--baud','460800','--after','no-reset-stub','write-flash','0x0',$image)
        Invoke-Esp @('verify-flash','0x0',$image)
    }
    'Monitor' {
        $arguments = @((Join-Path $PSScriptRoot 'serial_r01.py'),$Target,'monitor')
        if ($MonitorLog) { $arguments += @('--log',$MonitorLog) }
        Invoke-Checked $Python $arguments
    }
    'Configure' { Invoke-Checked $Python @((Join-Path $PSScriptRoot 'serial_r01.py'),$Target,'configure') }
    'Smoke' {
        $arguments = @((Join-Path $PSScriptRoot 'serial_r01.py'),$Target,'smoke')
        if ($MonitorLog) { $arguments += @('--log',$MonitorLog) }
        Invoke-Checked $Python $arguments
    }
}
