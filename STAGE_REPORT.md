# 阶段1报告：骨架与数据层（2026-12-16，Muse 直接完成）

## 做了什么（逐小步提交）
- 1a 新骨架：src/LocalStockManager.Core（net11.0）、src/LocalStockManager（net11.0-windows10.0.19041.0 WPF 最小占位，阶段2填充）、tests/LocalStockManager.Tests（net11.0）；global.json 升 .NET SDK 11.0.101；slnx 加入新项目。
- 1b Models/Migration、1c StockService/Queries、1d Maintenance/RecognitionMemory/ProductTerms/ExcelExporter 迁入新 Core（命名空间 LocalStockManager.Core）。RecognitionMemory 依赖识别类型，按目标结构把原 Stock.Recognition 全部文件迁入 Core/Recognition（命名空间 LocalStockManager.Core.Recognition）及 Core 识别包装层（QwenRecognition/InvoiceParser/RecognitionProductMatching），阶段3再重写精简。行为不变：schema v2、user_version、WAL/外键、v1→v2 保护备份迁移、未知 schema 拒绝打开、数据路径、.stockbackup 格式、不允许负库存、作废整单回滚、出货渠道必填只扣仓库、三年结转、纠错记忆两单规则。
- 1e 合并 Stock.Tests（10 文件 + Fixtures/v1.sql）；1f 合并 Stock.Recognition.Tests（6 文件，子命名空间 Recognition）。同名 QwenTests/RecognitionCompatibilityTests 已逐方法对账：方法集相同、入口不同（Core 包装层 vs 共享层），两份保留（共享层改名 *SharedTests），核心规则覆盖不删减。
- 删除：tests/Stock.DesktopHarness（WPF 性能探针）、已合并的旧 tests/Stock.Tests 与 tests/Stock.Recognition.Tests（slnx 同步移除）。
- 旧 src/Stock.Core、src/Stock.Recognition 保留并在 csproj 标注待删：旧 Desktop/RecognitionLab 仍引用其命名空间，阶段2/3 切到新 Core 后删除。本阶段未动 Desktop/Recognition/Lab 业务代码。

## 测试结果
- Linux（.NET SDK 11.0.101）：dotnet test tests/LocalStockManager.Tests 全绿，281 通过 / 0 失败 / 0 跳过（含骨架冒烟 1 个；1e 时 158 个，1f 合并后 281 个）。
- 仅警告 NU1903：SQLitePCLRaw.lib.e_sqlite3 2.1.11 已知高危漏洞（Microsoft.Data.Sqlite 10.0.0 传递依赖，1.3.0 既有）；后续阶段评估升级 Sqlite 包。
- PerformanceTests 的 20 万行方法无 [Fact]/[Theory] 标记，未实际运行（与阶段0记录一致，未删）。

## LOC（src+tests 下 .cs+.xaml 物理行数）
- 基线 7,543，目标 ≤3,771。
- 新结构口径（LocalStockManager.Core 2,065 + LocalStockManager 29 + LocalStockManager.Tests 1,251）= 3,345，已低于目标；但 WPF 尚为占位、识别层未精简，阶段2/3 填充后需复测。
- 全仓口径 = 9,572，高于基线：新旧 Core/Recognition 双份并存（旧 Stock.Core 1,242 + Stock.Recognition 823 + Desktop 2,896 + RecognitionLab 1,101 + SharedUi 165 待阶段2/3/5 删除），不假减半，最终阶段5全仓达标。

## 未验证项（待 Windows 验收）
- WPF 新骨架仅保证 csproj/XAML 结构自洽，Linux 未构建；DPAPI 设置往返仍在旧 Desktop 的 DesktopSmoke，未迁未验；摄像头、安装升级未验。
- 未真实调用 DeepSeek/千问付费 API；识别准确率结论仍待真实调用实测（阶段3）。
- 未 push GitHub，未改 main。
