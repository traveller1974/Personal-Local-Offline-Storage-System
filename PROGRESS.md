# 重构进度（断点保护）

分支 refactor/v2，基线 f9767c7，LOC 基线 7,543（src+tests .cs+.xaml），目标 ≤3,771。
模型：gemini-4-hydrogen 普通档。撞 429 退避续跑，先读本文件与 git log，不重做已提交步骤。

- [x] stage0 冻结规格
- [ ] stage1 骨架与数据层
- [ ] stage2 库存与手工业务
- [ ] stage3 照片与识别（含成本/千问专项）
- [ ] stage4 导出与设置
- [ ] stage5 打包与收尾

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
