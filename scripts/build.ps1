# Native C++20/Win32 Build, Test, Publish & Package Script
param([string]$Version = "2.0.0")
$ErrorActionPreference = "Stop"

$root = Split-Path $PSScriptRoot -Parent
$vcvars = "D:\Visual Studio\Visual Studio 2026\VC\Auxiliary\Build\vcvars64.bat"
$cmake = "D:\Visual Studio\Visual Studio 2026\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe"
$ninja = "D:\Visual Studio\Visual Studio 2026\Common7\IDE\CommonExtensions\Microsoft\CMake\Ninja\ninja.exe"
$buildDir = Join-Path $root "build"
$publishDir = Join-Path $root "artifacts\publish"

if (-not (Test-Path $vcvars)) { throw "找不到 vcvars64.bat: $vcvars" }
if (-not (Test-Path $cmake))  { throw "找不到 cmake.exe: $cmake" }
if (-not (Test-Path $ninja))  { throw "找不到 ninja.exe: $ninja" }

Write-Host "[1/4] Configuring & building Release (MSVC C++20 + /O2 /GL /LTCG)..." -ForegroundColor Cyan
New-Item -ItemType Directory -Force -Path $buildDir | Out-Null
$cache = Join-Path $buildDir "CMakeCache.txt"
if (Test-Path $cache) { Remove-Item $cache -Force }
$cmdScript = Join-Path $buildDir "build-release.cmd"
$content = "@echo off`r`nchcp 65001 >nul`r`ncall `"$vcvars`" >nul`r`nif errorlevel 1 exit /b 1`r`n`"$cmake`" -S `"$root`" -B `"$buildDir`" -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_MAKE_PROGRAM=`"$ninja`" -DCMAKE_TRY_COMPILE_TARGET_TYPE=STATIC_LIBRARY -DCMAKE_POLICY_DEFAULT_CMP0141=NEW -DCMAKE_MSVC_DEBUG_INFORMATION_FORMAT=Embedded`r`nif errorlevel 1 exit /b 1`r`n`"$cmake`" --build `"$buildDir`" --config Release`r`nif errorlevel 1 exit /b 1`r`nexit /b 0`r`n"
[System.IO.File]::WriteAllText($cmdScript, $content, (New-Object System.Text.UTF8Encoding($false)))
& cmd.exe /d /c "`"$cmdScript`""
if ($LASTEXITCODE -ne 0) { throw "编译失败 (exit code $LASTEXITCODE)" }

Write-Host "[2/4] Running automated unit & compatibility tests..." -ForegroundColor Cyan
& (Join-Path $buildDir "LocalStockManagerTests.exe")
if ($LASTEXITCODE -ne 0) { throw "测试未通过" }

Write-Host "[3/4] Publishing minimal single-EXE package..." -ForegroundColor Cyan
if (Test-Path $publishDir) { Remove-Item $publishDir -Recurse -Force }
New-Item -ItemType Directory -Force -Path $publishDir | Out-Null
Copy-Item (Join-Path $buildDir "LocalStockManager.exe") -Destination $publishDir -Force

$origDocs = "D:\workspace\Muse工作区\库存软件验收-20261217\repo\docs"
foreach ($doc in @("使用说明.md", "给爸妈的操作说明.md")) {
    try {
        $src = Join-Path $origDocs $doc
        if (Test-Path $src -ErrorAction Stop) { Copy-Item $src -Destination $publishDir -Force -ErrorAction Stop }
    } catch { }
}

$exeSize = (Get-Item (Join-Path $publishDir "LocalStockManager.exe")).Length
$pubStats = Get-ChildItem $publishDir -Recurse -File | Measure-Object -Property Length -Sum
Write-Host ("Publish EXE: {0:N2} KB ({1:N2} MB)" -f ($exeSize / 1KB), ($exeSize / 1MB)) -ForegroundColor Green
Write-Host ("Publish Dir: {0} files, {1:N2} MB" -f $pubStats.Count, ($pubStats.Sum / 1MB)) -ForegroundColor Green

Write-Host "[4/4] Creating Release ZIP & SHA-256..." -ForegroundColor Cyan
$zipName = "LocalStockManager-v$Version-native-win-x64.zip"
$zipPath = Join-Path $root "artifacts\$zipName"
if (Test-Path $zipPath) { Remove-Item $zipPath -Force }
Add-Type -AssemblyName System.IO.Compression.FileSystem
[System.IO.Compression.ZipFile]::CreateFromDirectory($publishDir, $zipPath, [System.IO.Compression.CompressionLevel]::Optimal, $false)
$hash = (Get-FileHash $zipPath -Algorithm SHA256).Hash.ToLowerInvariant()
"$hash  $zipName" | Set-Content -Encoding ascii "$zipPath.sha256"
$zipSize = (Get-Item $zipPath).Length
Write-Host ("Release ZIP: {0:N2} KB ({1:N2} MB)" -f ($zipSize / 1KB), ($zipSize / 1MB)) -ForegroundColor Green
Write-Host "SHA-256: $hash"
