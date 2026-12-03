# PlantHub · 家庭智慧灌溉系统

PlantHub 面向家庭阳台，采用 ESP32-S3 在设备端运行。产品目标是通过手机、平板或电脑浏览器在家庭局域网内管理植物、查看环境和控制灌溉。

**PlantHub v0.2.0 已发布并通过定向实物验收。** 本版本适用于可信家庭局域网内、有人值守的 Rev B 原型，已在家庭阳台部署两盆植物。设备通过家庭 Wi-Fi 独立运行。在同一局域网内，从路由器客户端列表查询设备 IP，再用浏览器打开。可在路由器为设备保留地址，方便重启后访问。

Web 支持植物管理、环境与土壤监测、手动、定时、智能及顺序分组灌溉、历史曲线、设备配置和固件升级。Windows 模拟器可试用同一套页面。正式固件已验证正常 OTA、配置及历史接续、升级后的自动暂停。见 [v0.2.0 正式实物验收](hardware/rev-b/README.md#v020-正式实物验收)及[开发路线](docs/ROADMAP.md)。

Rev B 传感器全天采集，默认间隔为 5 分钟。Core 默认只在本地时间 05:00 至 23:00 允许自动灌溉。采集间隔和自动灌溉时段均可配置，边界与例外见[产品规范](docs/PRODUCT_SPEC.md#灌溉规则)。

## 快速开始

空白 Rev B 主控使用 USB 首次安装包，按包内说明授权初始化存储并首次配网。已有设备支持网页 OTA 时，使用 OTA 升级包。`v0.1.0` 设备按 OTA 包内说明使用 USB 更新实际启动的应用分区，保留原有数据。安装前核对硬件和 SHA-256，升级后检查设备再主动恢复自动灌溉。下载及完整说明见 [GitHub v0.2.0 正式发布](https://github.com/lllllosers/PlantHub/releases/tag/v0.2.0)。

在 Windows 项目根目录双击 `Start-PlantHub.bat`。服务就绪后自动打开 [模拟器](http://127.0.0.1:8080/)，用 `Stop-PlantHub.bat` 正常停止。首次构建工具、示例配置及诊断方法见[模拟器使用说明](docs/DEVELOPMENT.md#windows-模拟器)。

### 固件和 Native 测试

准备 Git、pioarduino Core 6.1.18 和用于 Native 测试的 GCC。`PLATFORMIO_CORE_DIR` 指向本机正式工具链目录。在项目根目录使用 PowerShell 执行构建。依赖准备与版本见[开发指南](docs/DEVELOPMENT.md)。

```powershell
$plantHubPio = Join-Path $env:PLATFORMIO_CORE_DIR 'penv\Scripts\pio.exe'
& $plantHubPio run --disable-auto-clean -e planthub_rev_b
& $plantHubPio test -e native
```

硬件版本为 V0.1 Rev B。设备每次启动会暂停自动灌溉。正式电控外壳、可靠分线、电气保护验证及长期无人值守验收仍待完成。烧录及实物试验须由负责人授权。见 [Rev B 验收边界](hardware/rev-b/README.md#验收边界)。

## 项目文档

- [架构、ADR 与 API](docs/ARCHITECTURE.md) · 模块依赖、存储职责及 REST 接口
- [产品与 UI 规范](docs/PRODUCT_SPEC.md) · 业务、数据口径、视觉基线及参考图
- [开发路线](docs/ROADMAP.md) · M0～M7 范围与阶段进度
- [开发约定](AGENTS.md) · 长期开发约束
- [变更记录](CHANGELOG.md) · 版本变更
