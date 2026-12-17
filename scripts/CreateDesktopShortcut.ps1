# 给「库存管理」在桌面上建一个快捷方式，父母以后双击桌面图标就能打开。
# 用法：双击同目录的「创建桌面快捷方式.bat」即可；也可以带 -ExePath 指定程序位置。
param([string]$ExePath = "")
$ErrorActionPreference = "Stop"

if (-not $ExePath) {
    $candidates = @(
        (Join-Path $PSScriptRoot "LocalStockManager.exe"),
        (Join-Path (Split-Path $PSScriptRoot -Parent) "artifacts/publish/LocalStockManager.exe")
    )
    $ExePath = $candidates | Where-Object { Test-Path -LiteralPath $_ } | Select-Object -First 1
}
if (-not $ExePath -or -not (Test-Path -LiteralPath $ExePath)) {
    throw "没找到 LocalStockManager.exe，请把这个脚本放在软件同一个文件夹里再双击。"
}
$ExePath = (Resolve-Path -LiteralPath $ExePath).Path
$desktop = [Environment]::GetFolderPath("Desktop")
if (-not $desktop) { throw "没找到桌面文件夹。" }
$linkPath = Join-Path $desktop "库存管理.lnk"
$shell = New-Object -ComObject WScript.Shell
$link = $shell.CreateShortcut($linkPath)
$link.TargetPath = $ExePath
$link.WorkingDirectory = Split-Path $ExePath -Parent
$link.IconLocation = "$ExePath,0"
$link.Description = "本地库存管理"
$link.Save()
Write-Output "好了，桌面上已经有「库存管理」图标，以后双击它打开。"
