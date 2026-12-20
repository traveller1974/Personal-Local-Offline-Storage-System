param([string]$ExePath = "")
if (-not $ExePath) { $ExePath = Join-Path $PSScriptRoot "LocalStockManager.exe" }
$desktop = [Environment]::GetFolderPath("Desktop")
$lnk = Join-Path $desktop "库存管理（原生高速版）.lnk"
$ws = New-Object -ComObject WScript.Shell
$s = $ws.CreateShortcut($lnk)
$s.TargetPath = $ExePath
$s.WorkingDirectory = Split-Path $ExePath -Parent
$s.Description = "本地库存管理（原生高速版）"
$s.Save()
Write-Output "已创建桌面快捷方式：$lnk"
