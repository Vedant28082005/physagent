# PhysAgent firmware — flash helper (Windows / PowerShell)
#
# Sets every IDF env var, prepends every tool dir to PATH, then runs
# `idf.py -p <port> flash` (and optionally `monitor`).
#
# Usage:
#   .\flash.ps1                 # flash on COM3, no monitor
#   .\flash.ps1 -Port COM5      # flash on a different port
#   .\flash.ps1 -Monitor        # flash, then open serial monitor

param(
    [string]$Port    = "COM3",
    [switch]$Monitor = $false,
    [switch]$BuildOnly = $false
)

$ErrorActionPreference = "Stop"

$env:IDF_PATH            = "$env:USERPROFILE\esp\esp-idf"
$env:IDF_TOOLS_PATH      = "C:\esp-idf"
$env:IDF_PYTHON_ENV_PATH = "C:\esp-idf\python_env\idf5.2_py3.11_env"

$tools = @(
    "C:\esp-idf\tools\xtensa-esp-elf\esp-13.2.0_20230928\xtensa-esp-elf\bin",
    "C:\esp-idf\tools\cmake\3.27.7\bin",
    "C:\esp-idf\tools\ninja\1.11.1",
    "C:\esp-idf\python_env\idf5.2_py3.11_env\Scripts"
)
$env:PATH = ($tools -join ";") + ";" + $env:PATH

$idfPy  = "$env:USERPROFILE\esp\esp-idf\tools\idf.py"
$venvPy = "C:\esp-idf\python_env\idf5.2_py3.11_env\Scripts\python.exe"

Push-Location "$PSScriptRoot"
try {
    if ($BuildOnly) {
        & $venvPy $idfPy build
    } elseif ($Monitor) {
        & $venvPy $idfPy -p $Port flash monitor
    } else {
        & $venvPy $idfPy -p $Port flash
    }
} finally {
    Pop-Location
}
