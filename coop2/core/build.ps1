# Builds gta6coop.dll and the unit tests with the Visual Studio 2022 Build Tools
# (MSVC v143, CMake + Ninja that ship with them). Usage:
#   .\build.ps1            # Release build + run tests
#   .\build.ps1 -Debug     # Debug build
param([switch]$Debug, [switch]$NoTests, [int]$Jobs = 2)
$ErrorActionPreference = 'Stop'
$here = Split-Path -Parent $MyInvocation.MyCommand.Path
$vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
$vs = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if (-not $vs) { throw 'Visual Studio Build Tools with the C++ workload not found.' }
$vcvars = Join-Path $vs 'VC\Auxiliary\Build\vcvars64.bat'
$cmakeDir = Join-Path $vs 'Common7\IDE\CommonExtensions\Microsoft\CMake'
$cmake = Join-Path $cmakeDir 'CMake\bin\cmake.exe'
$ninja = Join-Path $cmakeDir 'Ninja\ninja.exe'
$config = if ($Debug) { 'Debug' } else { 'RelWithDebInfo' }
$build = Join-Path $here "build\$config"

# Import the MSVC environment into this PowerShell process (vcvars looks for vswhere on PATH).
$env:PATH = "$(Split-Path $vswhere);$env:PATH"
cmd /c "`"$vcvars`" >nul 2>nul && set" | ForEach-Object {
    if ($_ -match '^([^=]+)=(.*)$') { Set-Item -Path "env:$($Matches[1])" -Value $Matches[2] }
}

& $cmake -S $here -B $build -G Ninja "-DCMAKE_MAKE_PROGRAM=$ninja" "-DCMAKE_BUILD_TYPE=$config" `
    -DCMAKE_C_COMPILER=cl -DCMAKE_CXX_COMPILER=cl | Out-Host
if ($LASTEXITCODE) { throw "cmake configure failed ($LASTEXITCODE)" }
& $cmake --build $build -j $Jobs | Out-Host
if ($LASTEXITCODE) { throw "build failed ($LASTEXITCODE)" }

if (-not $NoTests) {
    & (Join-Path $build 'coop2_tests.exe') | Out-Host
    if ($LASTEXITCODE) { throw "tests failed ($LASTEXITCODE)" }
}
Get-Item (Join-Path $build 'gta6coop.dll') | Select-Object FullName, Length, LastWriteTime
