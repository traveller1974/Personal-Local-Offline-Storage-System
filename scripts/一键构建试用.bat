@echo off
chcp 65001 >nul
title 本地库存管理（原生高速版）构建与试用
cd /d "%~dp0\.."
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0build.ps1"
if errorlevel 1 (
  echo.
  echo 构建失败，请查看上方提示。
  pause
  exit /b 1
)
set "LOCALSTOCKMANAGER_DATA_DIR=D:\workspace\Muse工作区\库存软件验收-20261217\test-data"
echo.
echo 构建成功！正在启动原生高速版（使用 test-data 隔离测试数据）...
start "" "%~dp0..\artifacts\publish\LocalStockManager.exe"
