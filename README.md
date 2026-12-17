# 本地库存管理 2.0.0-dev（重构版）

给家里小店用的本地库存工具：送货单拍照识别进货，店里加仓库合计，进货减卖出，先粗算、慢慢校准。
Windows 11 x64、WPF / .NET 11、SQLite，数据全在本机，手工业务断网可用。缺件只作可选标记和备注参考，不作账、不拦截出货。

> 本版是 1.3.0 的重构版（分支 refactor/v2），尚未在 Windows 实机验收，见 [已知限制](docs/已知限制.md)。

## 日常怎么用

- 首页速查：搜型号/颜色，看店里、仓库各几件，低库存有提醒。
- 卖出：搜到货品点减 1，记错了可撤销。
- 拍照进货：选图或拍照，框选裁剪，确认截图后才上传识别；左图右填核对，补漏、改数量，最终确认才入库。
- 自己填单进货、出货、调拨、作废、盘点调整（填实数、记原因）都在主页。
- 配件只有型号也能建档，适配车型用一次记一次。
- 导出 Excel、备份恢复、诊断包在「更多设置」次要入口，日常路径不出现术语。

## 识别与费用

- 默认千问 `qwen3.5-ocr`（约 0.003 元/次，估算）；看不清时提示后、经确认才升级 DeepSeek `deepseek-flash`（约 0.010 元起，估算），升级前明示预估费用，绝不静默切换或自动重试付费。
- 同一张图识别过会走本机缓存，不重复付费；补充请求默认关。
- 断网可用 Windows 系统自带离线识别兜底，或手工填单。
- 细节见 [识别成本与准确率](docs/识别成本与准确率.md)。识别结果必须人工核对，数量矛盾只提示、不凑数，不确定的字段留空。

## 数据与备份

- 数据在 `%LOCALAPPDATA%\LocalStockManager`，与 1.3.0 同路径，升级保留库存、照片、设置和备份。
- schema v3 增量迁移：旧 v2 数据只读兼容，迁移前先做保护备份；`.stockbackup` 向后兼容读旧版。
- 自动备份每天一份、保留最近 14 份；恢复前先备份当前账，校验成功才替换，不合并。
- 识别密钥按服务分别用 Windows 当前用户加密（DPAPI）保存在本机，不进源码、备份、诊断包、日志或安装包。
- 预配置导入：儿子预置识别服务与密钥，父母零配置；预配置文件含明文密钥，只私下传递、导入后立即删除。

## 文档

- [给爸妈的操作说明](docs/给爸妈的操作说明.md)（一页图文，打印贴墙）
- [使用说明](docs/使用说明.md)
- [已知限制](docs/已知限制.md)
- [识别成本与准确率](docs/识别成本与准确率.md)
- [第三方组件声明](THIRD-PARTY-NOTICES.md)

## 构建

需要 .NET 11 SDK（见 `global.json`）。本地 Windows 一条命令：

```powershell
powershell -ExecutionPolicy Bypass -File scripts/build.ps1 -Version 2.0.0
```

还原、跑测试、发布自包含 win-x64、打 zip 并生成 SHA-256，产物在 `artifacts/`，解压双击 `LocalStockManager.exe` 即可，不用另外装运行环境。
打 `v*` tag 时 GitHub Actions（`.github/workflows/release.yml`）在 windows-latest 上做同样的事并上传 Release 附件。

结构：`src/LocalStockManager.Core`（跨平台业务逻辑）+ `src/LocalStockManager`（WPF 界面与平台层）+ `tests/LocalStockManager.Tests`。
