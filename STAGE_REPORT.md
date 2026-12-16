# STAGE_REPORT

## 阶段0 冻结规格（2026-12-16，Muse 直接完成）

背景：Gemini（gemini-4-hydrogen）阶段0 自 2026-12-15 起多次撞 Vertex 429
RESOURCE_EXHAUSTED 未能启动，用户 2026-12-16 选定改由 Muse 直接做阶段0。
本阶段未启动 Gemini/run-stage.sh，未真实调用任何付费 API，未改业务代码，未 push。

### 做了什么
- 完整阅读 BRIEF.md、stage0.txt、README.md、docs/使用说明.md、docs/已知限制.md、
  docs/识图自动填单架构-v1.2.md、docs/样单人工基准.json 与 tests/ 全部测试文件，
  并抽查 Stock.Core/Stock.Desktop 源码核对路径、表名、类名。
- 新增 `docs/重构规格冻结.md`：核心业务规则、数据格式与兼容点、识别流程与数量校验、
  现有测试清单（逐文件）、LOC 基线复核、易丢功能风险清单20条、
  以及 brief 新增/变更要求与现状的差集（第7节）。
- 更新 PROGRESS.md：勾选 stage0，写入 `stage0: DONE`，日志注明执行者变更原因。

### 规格要点
- 业务：五元组货品身份（类型/名称/规格/颜色/编码）、标记随单不区分库存；
  仓库+店面双位置；期初/进货/出货（渠道必填、只扣仓库）/调拨/作废五种单据；
  事务校验、整单回滚、重复行合计校验、现状不允许负库存。
- 兼容：`%LOCALAPPDATA%\LocalStockManager\Data\stock.db` schema v2
  （user_version=2，WAL/FULL/外键）、`recognition-memory.db` schema v1、
  `.stockbackup`（含库+照片+核对记录，不含密钥，恢复拒绝 zip 穿越/不兼容库/缺照片）、
  DPAPI 按服务分别加密存同级 Settings 目录、未知 schema 拒绝打开不重置、
  v1→v2 保护备份后事务迁移、三年结转维护与时钟回拨防护。
- 识别：只上传确认截图、人工确认才入库、"已核对"可选；
  数量列实发优先且仅在列已确认/候选唯一/三列无矛盾时采用，矛盾只提示不凑数；
  纠错记忆两张不同单据才自动匹配、旧数量永不带入、参考最多3条；
  默认一次请求、补充最多一次（180秒总预算）、失败不重试不自动切换、迟到响应不覆盖人工填写；
  DeepSeek 分段图最多8张重叠30像素、本机禁止按名称去重。
- 准确率冻结口径：样单基准2单21行、39字段待确认；千问未通过自动填单验收
  （17行返8行、4行无法解析/返3行）；DeepSeek 21行数量全对但编码/颜色/类型仍有错，
  未通过全自动验收。解析测试通过≠识别准确度通过。

### LOC 复核结果
- 口径：src+tests 下 .cs+.xaml 物理行数。实测总计 **7,543 行**，与 brief 基线一致；
  src 6,227 / tests 1,316；.cs 7,213 / .xaml 330。目标 ≤3,771。
- 分项目：Desktop 2,896、Core 1,242、RecognitionLab 1,101、Recognition 823、SharedUi 165；
  Stock.Tests 759、Recognition.Tests 483、DesktopHarness 74。

### 风险清单摘要（详见规格第6节，共20条）
最易丢：数量列证据链与"只提示不凑数"、重复行/分区重号被去重、纠错记忆两单规则、
旧数量带入、作废整单回滚、三年结转与照片清理、备份恢复三类拒绝路径、
DPAPI 双服务密钥互不覆盖（现仅 smoke 覆盖，删 smoke 前须补测试）、
快照与身份分离、迟到响应覆盖人工填写、端点白名单与诊断脱敏、
同名测试文件（QwenTests/RecognitionCompatibilityTests 两处内容不完全相同）合并丢条目。

### 缺失与不确定项
- stage0 点名文件无缺失。另发现 tests/test_evaluate_samples.py（不在 LOC 口径内）。
- PerformanceTests.cs 的20万行方法无 [Fact]/[Theory] 标记，是否在 CI 实际运行未验证
  （本阶段未跑测试套件；阶段0为文档冻结，brief 亦允许降级该性能目标）。
- WPF 界面、DPAPI、摄像头、安装升级在 Linux 上未验证，待 Windows 验收（按 brief 标注）。
- 规格中 brief 新增要求（缺件备注、v3 迁移、识别分级/缓存、父母零配置等）为目标而非现状，
  已在规格第7节与现状分开列示。
