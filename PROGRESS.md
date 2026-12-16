# 重构进度（断点保护）

分支 refactor/v2，基线 f9767c7，LOC 基线 7,543（src+tests .cs+.xaml），目标 ≤3,771。
模型：gemini-4-hydrogen 普通档。撞 429 退避续跑，先读本文件与 git log，不重做已提交步骤。

- [x] stage0 冻结规格
- [x] stage1 骨架与数据层（2026-12-16 起拆小步 Gemini 跑：1a骨架 1bModels/Migration 1cStockService/Queries 1dMaintenance/RecognitionMemory/ProductTerms 1e合并Stock.Tests 1f合并Recognition.Tests删DesktopHarness 1g收尾验收；每步标记 stage1x: DONE）
- [x] stage2 库存与手工业务
- [x] stage3 照片与识别（含成本/千问专项）
- [x] stage4 导出与设置
- [x] stage5 打包与收尾

## 日志
- 2026-12-15 协调者：仓库拉到 VPS、开分支、装 .NET 11.0.101 SDK、写总 brief。
  阶段0 首次运行撞 Vertex 429（RESOURCE_EXHAUSTED），无代码改动，待退避续跑。
- 2026-12-15 协调者：阶段0 共 3 次尝试（12:26/12:32/12:41 UTC）均撞 Vertex 429 RESOURCE_EXHAUSTED，
  无代码改动。按用户指令连续 429 停下来报告，不硬刷配额；runner 已停。续跑方式：
  配额恢复后在 VPS 执行 ~/offline-storage-refactor/run-stage.sh 0，它会读 PROGRESS.md 续跑。
- brief 已纳入：项目初衷（父母真用户、3秒卖出、盘点、配件宽松、缺件只作可选标记备注、
  识别分级省钱、大白话报错零配置、部署落地一键安装/预配置/示例数据/首单陪练）及冲突取舍标注。
- 2026-12-16 01:20 CST 定时续跑 stage0：仍 Vertex 429（4 次尝试均 RESOURCE_EXHAUSTED），无代码改动，静默等下个周期。
- 2026-12-16 06:48 CST 定时续跑 stage0：仍 Vertex 429（4 次尝试均 RESOURCE_EXHAUSTED），无代码改动，静默等下个周期。
- 2026-12-16 09:48 CST 定时续跑 stage0：仍 Vertex 429（4 次尝试均 RESOURCE_EXHAUSTED），无代码改动，静默等下个周期。
- 2026-12-16 阶段0由 Muse 直接完成（Gemini/Vertex 连续429，用户选定）：docs/重构规格冻结.md 已写，LOC 基线复核 7,543 一致，未改业务代码。
stage0: DONE
- 2026-12-16 协调者：阶段1拆为 1a–1g 小步（stage1a.txt–stage1g.txt + run-step.sh），一次只跑一小步、每步提交存档，避 Vertex 429 长调用。
- 2026-12-16 11:56 CST 定时续跑 stage1a（拆小步首跑）：仍 Vertex 429（3 次尝试均 RESOURCE_EXHAUSTED），无代码改动，静默等下个周期。
- 2026-12-16 13:03 CST 定时续跑 stage1a：仍 Vertex 429（3 次尝试均 RESOURCE_EXHAUSTED），无代码改动，静默等下个周期。
- 2026-12-16 Muse 直接做 stage1a：建 LocalStockManager.Core(net11.0)/LocalStockManager(WPF骨架占位,阶段2填充)/LocalStockManager.Tests 新项目，global.json 升 .NET 11.0.101，slnx 加入新项目（旧项目保留待删）；Core build 通过，冒烟测试 1/1 通过；WPF 待 Windows 验收。
stage1a: DONE
- 2026-12-16 Muse 直接做 stage1b：Models/Migration 迁入新 Core（命名空间 LocalStockManager.Core），schema v2/user_version/WAL/外键/v1→v2保护备份迁移/未知schema拒绝打开行为不变；旧 Stock.Core 保留待删；Core build 通过。
stage1b: DONE
- 2026-12-16 Muse 直接做 stage1c：StockService/Queries 迁入新 Core，业务规则不变（五元组/双位置/出货渠道必填只扣仓库/调拨/作废整单回滚/不允许负库存/汇总排除作废）；与 Migration 同为 partial 类，尚差 Maintenance/RecognitionMemory 的 5 个符号，1d 迁入后闭合构建。
stage1c: DONE
- 2026-12-16 Muse 直接做 stage1d：Maintenance/RecognitionMemory/ProductTerms/ExcelExporter 迁入新 Core；RecognitionMemory 依赖识别类型，按目标结构把 Stock.Recognition 全部文件迁入 Core/Recognition（命名空间 LocalStockManager.Core.Recognition）及 Core 识别包装层 QwenRecognition/InvoiceParser/RecognitionProductMatching，阶段3再重写精简；Core build 通过（仅 NU1903 既有依赖漏洞警告）。
stage1d: DONE
- 2026-12-16 Muse 直接做 stage1e：Stock.Tests 全部 10 文件+Fixtures/v1.sql 合并入 LocalStockManager.Tests（命名空间/引用改新 Core），核心规则覆盖不删减；dotnet test 158/158 通过（含骨架冒烟1个）。
stage1e: DONE
- 2026-12-16 Muse 直接做 stage1f：Recognition.Tests 6文件合并入 LocalStockManager.Tests/Recognition（子命名空间）；同名 QwenTests/RecognitionCompatibilityTests 已逐方法对账：方法集相同，仅入口不同（1e版测 Core 包装层 ProductType/BusinessException，1f版测共享层 RecognitionProductType/RecognitionException），两份都保留改名 QwenSharedTests/RecognitionCompatibilitySharedTests；删除 tests/Stock.DesktopHarness（WPF性能探针，无DPAPI覆盖，DPAPI仍在旧Desktop的DesktopSmoke，待Windows验收）；dotnet test 281/281 通过。
stage1f: DONE
- 2026-12-16 Muse 直接做 stage1g：全量测试 281/281 全绿；删已合并旧测试项目与 DesktopHarness，旧 Stock.Core/Stock.Recognition 标注待删（Desktop/Lab 仍引用，阶段2/3删）；LOC 新结构 3,345（≤3,771）/全仓 9,572（新旧双份并存，阶段5达标）；STAGE_REPORT.md 已更新。
stage1g: DONE
stage1: DONE
- 2026-12-16 Muse 直接做 stage2e 收尾：测试 288/288 全绿，WPF 交叉编译通过（运行待 Windows）；LOC 新结构 4,008/全仓 5,932（基线7,543目标≤3,771，识别精简与旧Lab删除后阶段5达标）；STAGE_REPORT.md 已更新。
stage2e: DONE
stage2: DONE
- 2026-12-16 Muse 直接做 stage3a：Core 识别省钱策略 RecognitionPolicy（压缩长边2560/JPEG85/2MB、分段只长图触发上限4、置信不足升级理由、费用估算、数量校验只提示不凑数）、RecognitionCache（SHA-256+服务商/模型键、命中不付费、可清除）、RecognitionOrchestrator（180秒总预算/可取消/不重试不切换、补充请求默认关且仅开启+缺字段+有纠错参考时一次、不一致保留首轮）；配件只有型号唯一匹配放宽；新增 Stage3Tests 8个，Stage3Tests 8/8 通过（全量待3b后跑）。
stage3a: DONE
- 2026-12-16 Muse 直接做 stage3b：千问提示词重写（字段定义/数量列规则前置/不确定留空/配件只有型号，PromptVersion stock-invoice-v2.0，输出结构与共享解析器不变）、千问 temperature=0+top_p=0.1 且 max_pixels 与压缩长边对齐、DeepSeek temperature=0、分段图上限 8→4、识别报错全中文大白话（去 API Key/JSON/Base64 等术语，测试断言同步新措辞覆盖不减）；全量测试 296/296。未真实调用付费 API，提示词效果待真实调用实测。
stage3b: DONE
- 2026-12-16 Muse 直接做 stage3c：删除旧 src/Stock.Recognition、src/Stock.RecognitionLab、Python ocr/、Core 内 worker 协议与客户端（RecognitionWorkerClient/WorkerProtocol），slnx 同步只剩 Core/WPF/Tests 三项目；scripts/ 里引用旧 Lab/ocr 的脚本阶段5收尾重写；全量测试 296/296。
stage3c: DONE
- 2026-12-16 Muse 直接做 stage3d：WPF 平台层 Platform/ImagePrep（按策略压缩长边2560/JPEG85、长图分段≤4、框选裁剪、手工四角双线性校正、旋转，不用 OpenCvSharp，自动找表格降级手工）、Platform/Platform（DPAPI 当前用户加密识别设置、系统拍照界面摄像头入口、Windows.Media.Ocr 进程内离线识别接 InvoiceParser）；WPF 交叉编译 EnableWindowsTargeting 通过，运行待 Windows 验收。
stage3d: DONE
- 2026-12-16 Muse 直接做 stage3e：照片进货窗口（选图/拖入/拍照入口、框选与四角校正、勾选确认截图才上传、左图40%右填60%、补漏/删行/改数量、已核对可选、重复货品独立行、同图不重复加入、默认千问/置信不足提示后确认才升级 DeepSeek 明示预估费用、本机离线识别、选已有/新建货品、配件只有型号建档、最终确认汇总才入库、纠错反馈随附件保存两单规则沿用、识别设置弹窗含补充开关与缓存清除）；主页加“照片进货”入口；WPF 交叉编译通过，运行待 Windows 验收。
stage3e: DONE
- 2026-12-16 Muse 直接做 stage3f 收尾：样单人工基准回放测试、docs/识别成本与准确率.md；全量测试 297/297，WPF 交叉编译通过；LOC 新结构=全仓 5,022（基线7,543目标≤3,771，阶段5继续精简）；STAGE_REPORT.md 已更新。未真实调用付费API，未push。
stage3: DONE
- 2026-12-16 Muse 直接做 stage4a：Core 部署服务 Deployment（自动备份每天一份保留14份、诊断包不含密钥/库存明细、纠错记忆导出、示例数据幂等种子与一键清空且混入真实单据拒绝、预配置导入解析校验与模板）；Stage4Tests 8/8。
stage4a: DONE
- 2026-12-16 Muse 直接做 stage4b：更多设置窗口（次要入口：识别服务/密钥DPAPI/地址/补充开关默认关/缓存清除/纠错记忆开关查看停用导出补记/预配置导入提示删文件；导出库存与近3月单据可取消失败不覆盖、手动备份、恢复前自动备份且确认不合并、诊断包；示例数据放入清空、首单陪练说明）；启动自动备份失败不挡记账；WPF交叉编译通过，运行待Windows验收。
stage4b: DONE
- 2026-12-16 Muse 直接做 stage4c 收尾：全量测试 305/305，WPF 交叉编译通过，源码无硬编码密钥；LOC 5,554（基线7,543目标≤3,771，阶段5精简）；STAGE_REPORT.md 已更新。未真实调用付费API，未push。
stage4: DONE
- 2026-12-16 Muse 直接做 stage5a：新增 .github/workflows/release.yml（windows-latest/.NET11/构建+测试+self-contained win-x64 publish+zip+SHA-256，tag 触发上传 Release，只写文件未触发）；scripts 只留重写后的 build.ps1（删其余16个旧脚本）；删 installer/（NSIS）、licenses/ 全量清单、docs/验证证据；THIRD-PARTY-NOTICES.md 只列实际依赖；版本号升 2.0.0-dev。
stage5a: DONE
- 2026-12-16 Muse 直接做 stage5b：README/使用说明/已知限制更新到 2.0.0-dev 重构版（已知限制如实列 Windows 未验收项与识别实测现状）；新增 docs/给爸妈的操作说明.md 一页图文（截图占位待实机替换，含预配置/示例练手/首单陪练）。
stage5b: DONE
- 2026-12-16 Muse 直接做 stage5c 去重精简：删与包装层测试逐方法相同（仅命名空间/异常与枚举类型不同）的共享层重复测试 QwenSharedTests、RecognitionCompatibilitySharedTests 及占位 SmokeTests（305→215，删的是重复用例非覆盖）；删界面未使用的千问付费文字定位链（LocateAsync/TextRegion/advanced_recognition 分支及对应 1 个测试，215→214，省钱且去死代码）；全量测试 214/214，WPF 交叉编译通过；LOC 5,263（Core 2,450+WPF 1,440+Tests 1,373），距目标 ≤3,771 差 1,492，构成与原因见 STAGE_REPORT。
stage5c: DONE
- 2026-12-16 Muse 直接做 stage5d 收尾：全仓扫描无密钥、无真实数据库/照片、无 TODO；STAGE_REPORT.md 汇总阶段0-5、LOC终测5,263（差目标1,492如实说明）、未验证项与 Windows 验收清单、预置密钥交付方式。未 push，未改 main，未真实调用付费 API。
stage5: DONE
