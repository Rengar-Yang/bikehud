# 只读串口日志（不烧录、不断开设备电源）
# 用法: .\esp-monitor.ps1 [-Port COM5] [-Baud 115200]
param(
    [string]$Port = "COM5",
    [int]$Baud = 115200
)
$ErrorActionPreference = "Stop"
$root = Split-Path (Split-Path $PSScriptRoot -Parent) -Parent
if (-not (Test-Path (Join-Path $PSScriptRoot "..\logs"))) {
    New-Item -ItemType Directory -Force -Path (Join-Path $PSScriptRoot "..\logs") | Out-Null
}
$log = Join-Path $PSScriptRoot "..\logs\esp-serial.log"
$py = "D:\ESP32IDF\MYTOOL\python_env\idf5.4_py3.11_env\Scripts\python.exe"
if (-not (Test-Path $py)) {
    $py = "python"
}
Write-Host "ESP serial -> $log"
& $py (Join-Path $PSScriptRoot "esp_serial_log.py") $Port $Baud (Resolve-Path (Split-Path $log -Parent) | ForEach-Object { Join-Path $_ "esp-serial.log" })
