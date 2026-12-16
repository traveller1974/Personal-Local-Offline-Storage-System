# 第三方组件声明（重构版 2.0.0-dev）

只列重构版实际使用的依赖。旧版的 Python OCR、OpenCvSharp、NSIS 安装器等已在重构中删除，不再随包分发。

## 运行时依赖（随程序分发）

| 组件 | 版本 | 许可 / 用途 |
|---|---|---|
| .NET / WPF | 11（SDK 11.0.101） | MIT 与随包第三方声明；自包含桌面运行时 |
| Microsoft.Data.Sqlite | 10.0.0 | MIT；SQLite 本地数据库 |
| SQLitePCLRaw / SQLite | 随 Microsoft.Data.Sqlite 传递 | Apache-2.0 / Public Domain |
| CommunityToolkit.Mvvm | 8.4.0 | MIT；界面 MVVM 源生成器 |

## 测试依赖（不随程序分发）

| 组件 | 版本 | 许可 / 用途 |
|---|---|---|
| xunit / xunit.runner.visualstudio | 2.9.3 / 3.1.0 | Apache-2.0 / MIT；单元测试 |
| Microsoft.NET.Test.Sdk | 17.14.1 | MIT；测试宿主 |
| ClosedXML | 0.105.0 | MIT；仅测试中读回校验导出的 Excel |

NuGet 传递依赖的固定版本保存在各项目 `packages.lock.json`。
库存业务代码自行实现，参考了 MIT 授权的 [InventorySystem](https://github.com/mbilalakmal/InventorySystem) 的本地库存思路，未复制其源码。
不包含 Office、不分发 Windows 字体。离线识别使用 Windows 系统自带的 Windows.Media.Ocr，不打包任何模型。
