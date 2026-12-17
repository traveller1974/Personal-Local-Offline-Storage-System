# 本地 Windows 构建：还原 -> 测试 -> 发布自包含 win-x64 -> 打 zip 并算 SHA-256。
# 用法：powershell -ExecutionPolicy Bypass -File scripts/build.ps1 [-Version 2.0.0]
param([string]$Version = "2.0.0")
$ErrorActionPreference = "Stop"
$root = Split-Path $PSScriptRoot -Parent
Set-Location -LiteralPath $root
$env:DOTNET_NOLOGO = "1"

dotnet restore LocalStockManager.slnx --locked-mode
if ($LASTEXITCODE -ne 0) { throw "还原失败：若提示找不到某个包，多半是包源里缺 win-x64 运行时包，去掉 RestoreSources 环境变量后重跑，即可从 NuGet 官方源补下载。" }

dotnet test tests/LocalStockManager.Tests/LocalStockManager.Tests.csproj -c Release --no-restore
if ($LASTEXITCODE -ne 0) { throw "测试失败" }

$publish = Join-Path $root "artifacts/publish"
if (Test-Path $publish) { Remove-Item $publish -Recurse -Force }
dotnet publish src/LocalStockManager/LocalStockManager.csproj -c Release --no-restore -r win-x64 --self-contained true "-p:Version=$Version" -o $publish
if ($LASTEXITCODE -ne 0) { throw "发布失败：若提示找不到 win-x64 运行时包，去掉 RestoreSources 环境变量后重跑。" }

Copy-Item docs/使用说明.md, docs/已知限制.md, docs/给爸妈的操作说明.md, THIRD-PARTY-NOTICES.md -Destination $publish -Force

$name = "LocalStockManager-v$Version-win-x64"
$zip = Join-Path $root "artifacts/$name.zip"
if (Test-Path $zip) { Remove-Item $zip -Force }
Compress-Archive -Path "$publish/*" -DestinationPath $zip
$hash = (Get-FileHash $zip -Algorithm SHA256).Hash.ToLowerInvariant()
"$hash  $name.zip" | Set-Content -Encoding ascii "$zip.sha256"
Write-Output "完成：$zip"
Write-Output "SHA-256：$hash"
Write-Output "解压后双击 LocalStockManager.exe 即可使用，不用另外装运行环境。"
