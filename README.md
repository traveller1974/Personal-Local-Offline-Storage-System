# LocalStockManager Native（C++20 / Win32 原生重构版）

面向两轮电动车夫妻店的本地离线库存管理软件 **v2.0.0（schema v6）原生 C++20 / Win32 重构版**。在不减少任何功能的前提下，完全移除 .NET 运行时与 WPF 依赖，直连 Windows 系统自带的 `winsqlite3.dll`（SQLite 3.53.4）、GDI/GDI+、WIC、WinHTTP、DPAPI 与 C++/WinRT，实现与原 WPF v2.0.0-dev 数据目录及 `stock.db` **100% 二进制兼容**。

## 实测对比（vs C#/.NET 11 WPF v2.0.0 基线）

| 指标 | WPF v2.0.0 基线 | 原生 C++20 / Win32 实测 | 提升 / 削减倍数 |
|---|---:|---:|---:|
| 发布目录体积 | 172.71 MB（425 个文件） | **1.46 MB（3 个文件）** | **缩小 118.3×**（文件数减少 **141.7×**） |
| 主程序单文件 EXE | —（需携带 .NET 运行时） | **1.45 MB（1,486 KB）** | — |
| Release ZIP 包 | 73.70 MB（73,695,602 B） | **0.65 MB（662.98 KB / 678,895 B）** | **缩小 108.6×** |
| Private 专用内存 | ~130–200 MB（估算基线） | **2.59–2.90 MB**（空库）/ **4.00 MB**（真实 `test-data` 含首图） | **约缩小 33–60×** |
| Working Set 物理内存 | ~130–200 MB（估算基线） | **14.33–15.70 MB**（空库）/ **18.61 MB**（真实 `test-data` 加载商品图） | **约缩小 7–13×**（5 线程 / 35–38 模块） |
| 冷启动至窗口就绪 | ~800–1500 ms（估算基线） | **29–61 ms**（同库热启动）/ **356 ms**（首次运行 + 真实库） | **约提速 15–30×**（热） |
| 20 万行明细分页查询 `queryMs` | 163.33 ms | **1.91–3.93 ms** | **提速 41.5×–85.6×** |
| 20 万行台账汇总 `summaryMs` | 183.09 ms | **0.0154–0.0319 ms** | **提速 5,740×–11,889×** |
| 20 万行 Excel 导出 `exportMs` | 5,644.78 ms | **279.94 ms**（热）/ **537.84 ms**（冷） | **提速 10.5×–20.2×**（产出 **5.61 MB** `.xlsx`） |

> 注：WPF 文件体积与 20 万行数据来自原项目 `artifacts\v1.1\performance\results.json` 实测基线；WPF 运行时内存与冷启动为典型 .NET 11 WPF 估算范围。

## 快速构建、测试与基准

### 环境依赖
- Visual Studio 2026（MSVC 14.51 x64，`vcvars64.bat`）
- CMake 4.3 + Ninja（VS 内置）
- Windows SDK `10.0.26100.0`（含 `winsqlite3.h/.lib` 与 `cppwinrt`）

### 一键构建、测试与打包
```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File ".\scripts\build.ps1"
```
或直接双击 `scripts\一键构建试用.bat`。产物位于 `artifacts\publish\`（单文件 `LocalStockManager.exe` 及说明文档）与 `artifacts\LocalStockManager-v2.0.0-native-win-x64.zip`。

### 单独运行测试与 20 万行基准
```powershell
.\build\LocalStockManagerTests.exe
.\build\LocalStockManagerBench.exe
```

## 目录结构

- `src/core/`：领域模型、SQLite 存储与 v1–v6 迁移、查询与列式内存索引（`queries.cpp`）、维护与备份恢复（`maintenance.cpp`）、流式 OOXML Excel 导出（`excel_exporter.cpp`）、ZIP/DEFLATE 并行编解码（`zip_codec.cpp`）、识别解析/记忆/WinHTTP 客户端、JSON 与 UTF-8 工具。
- `src/platform/`：DPAPI 与 1.3.0 旧密钥迁移设置存储（`settings_store.cpp`）、WIC 图像预处理与 96 项 LRU 缩略图缓存（`image_prep.cpp`）、C++/WinRT 离线 OCR 与相机桥接（`winrt_bridge.cpp`）。
- `src/ui/`：主题与 GDI/GDI+ 绘制、自绘圆角按钮与双缓冲虚拟表格、主窗口双标签页、13 个模态弹窗、批发客户与发单窗、拍照进货窗、设置与记忆窗。
- `res/`：Per-Monitor V2 DPI / Common Controls v6 / UTF-8 清单与版本资源。
- `tests/`：单元测试 + 真实 `test-data` 副本兼容测试（`test_main.cpp`）、20 万行性能与取消验证基准（`benchmark_main.cpp`）。
- `scripts/`：构建打包脚本与桌面快捷方式脚本。
- `docs/`：交接报告与已知限制。

## 数据路径与兼容

- 默认数据目录：`%LOCALAPPDATA%\LocalStockManager`（与 1.3.0 及 WPF v2.0.0-dev 完全一致）。
- 测试/验收隔离：设置环境变量 `LOCALSTOCKMANAGER_DATA_DIR` 指向独立目录即可隔离。
- 数据库 schema：v1–v6 自动增量迁移并先做保护备份；`.stockbackup` 支持备份与原子恢复。

## 重要红线

- **绝不**用真实业务数据直接做测试（始终复制到临时目录测试）。
- **绝不**提交真实单据照片（如 `D:\识别用图像`）、数据库文件、备份包或 API 密钥。
- **负库存规则有意设计**：成车/电池/充电器硬拦；配件允许负库存并警告放行，靠盘点校准。
- **无真删除**：真实单据仅支持作废并保留原单。
- **付费 API 调用、合并主分支、正式发版**前必须先经用户批准。
