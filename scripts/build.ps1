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
$publishExe = Join-Path $publish "LocalStockManager.exe"
$running = @(Get-Process -Name "LocalStockManager" -ErrorAction SilentlyContinue)
$blocking = @()
$unknownPath = @()
foreach ($proc in $running) {
    $procPath = $null
    try { $procPath = $proc.Path } catch { }
    if ($procPath) {
        if ([string]::Equals($procPath, $publishExe, [System.StringComparison]::OrdinalIgnoreCase)) { $blocking += $proc }
    } else {
        $unknownPath += $proc
    }
}
if ($blocking.Count -gt 0) { throw "库存软件还开着，请先关掉窗口再重新构建。" }
if ($unknownPath.Count -gt 0 -and (Test-Path $publish)) { throw "库存软件可能还开着（读不到它的位置），请先关掉窗口再重新构建。" }
if (Test-Path $publish) {
    try {
        Remove-Item $publish -Recurse -Force -ErrorAction Stop
    } catch {
        throw "清理旧的发布文件失败：多半是库存软件还没关、文件被占用。请先关掉软件窗口，再重新构建。"
    }
}
dotnet publish src/LocalStockManager/LocalStockManager.csproj -c Release --no-restore -r win-x64 --self-contained true "-p:Version=$Version" -o $publish
if ($LASTEXITCODE -ne 0) { throw "发布失败：若提示找不到 win-x64 运行时包，去掉 RestoreSources 环境变量后重跑。" }

Copy-Item docs/使用说明.md, docs/已知限制.md, docs/给爸妈的操作说明.md, THIRD-PARTY-NOTICES.md -Destination $publish -Force
Copy-Item scripts/CreateDesktopShortcut.ps1, "scripts/创建桌面快捷方式.bat" -Destination $publish -Force

$name = "LocalStockManager-v$Version-win-x64"
$zip = Join-Path $root "artifacts/$name.zip"
if (Test-Path $zip) { Remove-Item $zip -Force }
Compress-Archive -Path "$publish/*" -DestinationPath $zip
$hash = (Get-FileHash $zip -Algorithm SHA256).Hash.ToLowerInvariant()
"$hash  $name.zip" | Set-Content -Encoding ascii "$zip.sha256"
Write-Output "完成：$zip"
Write-Output "SHA-256：$hash"
$makensis = Get-Command makensis -ErrorAction SilentlyContinue
if ($makensis) {
    $setup = Join-Path $root "artifacts/LocalStockManager-v$Version-setup.exe"
    & $makensis.Source "/DAPP_VERSION=$Version" "/DPUBLISH_DIR=$publish" "/DOUTPUT_FILE=$setup" (Join-Path $root "installer/installer.nsi")
    if ($LASTEXITCODE -eq 0) { Write-Output "安装包：$setup（桌面快捷方式默认勾选）" }
    else { Write-Warning "安装包没生成好，不影响 zip 使用。" }
} else {
    Write-Warning "这台电脑没装 NSIS（makensis），跳过安装包；zip 和「创建桌面快捷方式」照常可用。"
}
try {
    & (Join-Path $root "scripts/CreateDesktopShortcut.ps1") -ExePath (Join-Path $publish "LocalStockManager.exe")
} catch {
    Write-Warning "桌面快捷方式没建好，不影响使用：$($_.Exception.Message)。可以双击发布包里的「创建桌面快捷方式」再试一次。"
}
Write-Output "解压后先双击「创建桌面快捷方式」，桌面上会出现「库存管理」图标；也可以直接双击 LocalStockManager.exe，不用另外装运行环境。"
