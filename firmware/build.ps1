# 源码在中文路径下，xtensa-gcc 会崩溃，所以同步到 D:\nav-firmware 再编译。
# 英文目录里可以开 ccache。不要每次 set-target：那会把 sdkconfig 改名并整表重配。
$ErrorActionPreference = "Stop"

$src = $PSScriptRoot
$dst = "D:\nav-firmware"
$idfTools = "D:\ESP32IDF\MYTOOL"
$idfPath = "D:\ESP32IDF\v5.4.1\esp-idf"
$py = Join-Path $idfTools "python_env\idf5.4_py3.11_env\Scripts\python.exe"
$ccacheHome = Join-Path $idfTools "tools\ccache\4.10.2\ccache-4.10.2-windows-x86_64"
$ccache = Join-Path $ccacheHome "ccache.exe"

foreach ($p in @(
    $py,
    (Join-Path $idfPath "tools\idf.py"),
    $ccache,
    (Join-Path $idfTools "activate_idf.ps1")
)) {
    if (-not (Test-Path -LiteralPath $p)) {
        throw "本机缺少编译工具: $p"
    }
}

New-Item -ItemType Directory -Force -Path "D:\tmp", $dst, "D:\ccache\tmp" | Out-Null

& robocopy $src $dst /E /MT:16 /XD build /NFL /NDL /NJH /NJS /NP
if ($LASTEXITCODE -ge 8) { exit $LASTEXITCODE }

$env:IDF_TOOLS_PATH = $idfTools
$env:IDF_PATH = $idfPath
$env:PYTHONUTF8 = "1"
$env:TEMP = "D:\tmp"
$env:TMP = "D:\tmp"
$env:IDF_CCACHE_ENABLE = "1"
$env:CCACHE_DIR = "D:\ccache"
$env:CCACHE_TEMPDIR = "D:\ccache\tmp"
$env:CCACHE_MAXSIZE = "8G"
Remove-Item Env:CCACHE_DISABLE -ErrorAction SilentlyContinue

. (Join-Path $idfTools "activate_idf.ps1")
$env:PATH = "$ccacheHome;$(Split-Path -Parent $py);D:\ESP32IDF\v5.4.1\git-wrap;" + $env:PATH

Set-Location $dst

$sdk = Join-Path $dst "sdkconfig"
$cache = Join-Path $dst "build\CMakeCache.txt"
$needTarget = -not (Test-Path -LiteralPath $cache)
if (-not $needTarget) {
    $needTarget = -not (Select-String -LiteralPath $sdk -Pattern 'CONFIG_IDF_TARGET="esp32s3"' -Quiet -SimpleMatch)
}
if ($needTarget) {
    & $py (Join-Path $env:IDF_PATH "tools\idf.py") --ccache set-target esp32s3
    if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
}

$idfArgs = @("build")
if ($args.Count -gt 0) { $idfArgs = $args }
& $py (Join-Path $env:IDF_PATH "tools\idf.py") --ccache @idfArgs
$code = $LASTEXITCODE

Write-Host ""
& $ccache -s
if ($code -eq 0) {
    Write-Host "固件: $dst\build\bikehud.bin"
}
exit $code
