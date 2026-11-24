# 编译器在中文路径下会崩溃，所以同步到 D:\nav-firmware 再编译。
$ErrorActionPreference = "Stop"
$src = $PSScriptRoot
$dst = "D:\nav-firmware"
New-Item -ItemType Directory -Force -Path D:\tmp, $dst | Out-Null
& robocopy $src $dst /E /XD build /NFL /NDL /NJH /NJS /NP
if ($LASTEXITCODE -ge 8) { exit $LASTEXITCODE }

$env:IDF_TOOLS_PATH = "D:\ESP32IDF\MYTOOL"
$env:IDF_PATH = "D:\ESP32IDF\v5.4.1\esp-idf"
$env:PYTHONUTF8 = "1"
$env:TEMP = "D:\tmp"
$env:TMP = "D:\tmp"
. D:\ESP32IDF\MYTOOL\activate_idf.ps1
$env:IDF_CCACHE_ENABLE = "0"
$env:CCACHE_DISABLE = "1"
$env:PATH = "D:\ESP32IDF\MYTOOL\python_env\idf5.4_py3.11_env\Scripts;D:\ESP32IDF\v5.4.1\git-wrap;" + $env:PATH
$py = "D:\ESP32IDF\MYTOOL\python_env\idf5.4_py3.11_env\Scripts\python.exe"
Set-Location $dst
& $py "$env:IDF_PATH\tools\idf.py" set-target esp32s3
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
$env:CMAKE_BUILD_PARALLEL_LEVEL = "6"
& $py "$env:IDF_PATH\tools\idf.py" build
exit $LASTEXITCODE
