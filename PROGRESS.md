# 重构进度（断点保护）

分支 refactor/v2，基线 f9767c7，LOC 基线 7,543（src+tests .cs+.xaml），目标 ≤3,771。
模型：gemini-4-hydrogen 普通档。撞 429 退避续跑，先读本文件与 git log，不重做已提交步骤。

- [ ] stage0 冻结规格
- [ ] stage1 骨架与数据层
- [ ] stage2 库存与手工业务
- [ ] stage3 照片与识别（含成本/千问专项）
- [ ] stage4 导出与设置
- [ ] stage5 打包与收尾

## 日志
- 2026-12-15 协调者：仓库拉到 VPS、开分支、装 .NET 11.0.101 SDK、写总 brief。
  阶段0 首次运行撞 Vertex 429（RESOURCE_EXHAUSTED），无代码改动，待退避续跑。
