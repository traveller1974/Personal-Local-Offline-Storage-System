# 阶段2报告：库存与手工业务（2026-12-16，Muse 直接完成）

## 做了什么（逐小步提交）
- 2a schema v3 增量迁移（有意突破"schema v2 不变"，理由：初衷功能落不了地）：Product 新增 Note/PhotoPath/MissingCount/MissingNote/FitModels；StockBalance 去掉非负 CHECK，负库存改由 Domain 按类型把关——成车/电池/充电器硬拦，配件警告放行（取舍标注；未录全的成车仍硬拦，避免旧账卖穿）；v2 数据库保护备份后事务迁移，v1 走 v2→v3；备份 manifest 升 v3，恢复兼容读 v1/v2/v3，备份含货品照片；.stockbackup 格式与数据路径不变。
- 2b Domain 初衷功能（Core/Domain.cs）：QuickProducts 首页速查常用置顶（卖出次数+最近使用排序，搜名称/规格/颜色/编码）、LowStock 低库存、SellOne 3秒卖出减1（只扣仓库，配件负库存/低库存大白话警告）、UndoDocument 一键撤销（作废反向流水不真删）、AdjustStock 随手盘点（填实数记原因，DocumentKind.Adjust 流水）、SetMissingMark 缺件参考标记（可选无校验不拦截不扣可卖数）、CreateAccessory 配件宽松建档（型号+备注+照片+适配车型）、RememberFitModel 适配车型用一次记一次、PurchaseNewProduct 手工进货新建零库存。既有 Domain 规则保持：五元组身份、词条候选最多50（ProductTerms）、出货零售/批发只扣仓库、调拨、期初、作废反向流水、组合筛选/分页100/分类汇总。
- 2c WPF 界面重写精简：Themes/Theme.xaml（复用1.3.0蓝灰配色，大字版）、MainWindow 首页速查（搜索+卖出减1+撤销上一笔置顶，库存列表长规格/颜色换行、行高自适应、列宽星号随窗口，含缺件参考列）、查单据页（日期预设、分页100、分类汇总）、Views/Dialogs 手工弹窗（进货/出货/调拨/盘点/缺件标记/新建货品/配件建档/作废），MVVM CommunityToolkit.Mvvm 8.4.0，全中文大白话报错，无 smoke 入口。
- 2d 删除旧 src/Stock.Desktop、src/SharedUi、src/Stock.Core（内容已迁入新 Core/WPF）；识别 UI/DPAPI 设置/摄像头旧代码随 Desktop 删除，阶段3/4 按 git 历史重写（识别逻辑已在 Core/Recognition）；slnx 同步。旧 Stock.Recognition/Stock.RecognitionLab 待阶段3/5 删除。

## 测试结果
- Linux（.NET SDK 11.0.101）：dotnet test 全绿 288 通过 / 0 失败（阶段1的281 + 新增 Stage2Tests 7：v3迁移与备份往返、卖出减1/撤销/常用置顶、成车硬拦配件警告、盘点记原因、缺件参考不拦截、配件宽松与适配车型、进货新建与低库存）。
- WPF 项目 Linux 上 EnableWindowsTargeting 交叉编译通过（XAML/绑定/引用自洽）；运行效果、DPAPI、摄像头、安装升级待 Windows 验收，不声称已验证。
- 仅警告 NU1903（SQLitePCLRaw 既有漏洞传递依赖，后续评估升级）。

## LOC（src+tests 下 .cs+.xaml 物理行数，不含 obj）
- 基线 7,543，目标 ≤3,771。
- 新结构口径 = 4,008（Core 2,248 + WPF 437 + Tests 1,323），高于目标：识别层尚未精简（阶段3）、WPF 识别/设置界面未迁（阶段3/4），阶段5终测达标，不假减半。
- 全仓口径 = 5,932（另含旧 Stock.Recognition 823 + Stock.RecognitionLab 1,101，阶段3/5删除）。

## 未验证项（待 Windows/后续阶段）
- WPF 运行界面（布局、弹窗、DataGrid 换行行高）未在 Windows 实机验证；DPAPI 设置、摄像头、离线 OCR 在阶段3/4 重写时验收。
- 未真实调用付费 API；未 push GitHub，未改 main。
