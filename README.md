# PlantHub · 家庭智慧灌溉系统

PlantHub 面向家庭阳台，采用 ESP32-S3 在设备端运行。产品目标是通过手机、平板或电脑浏览器在家庭局域网内管理植物、查看环境和控制灌溉。

Windows 模拟器可在浏览器中配置植物、探头、水泵及分区，试用手动、定时、智能及顺序分组灌溉。统一 Rev B 固件集成共享页面、真实泵控、临时 AP 扫描配网及本地串口维护。家庭局域网内输入设备 IP 即可使用。阶段状态及实物待验事项见[开发路线](docs/ROADMAP.md)。首个正式软件版本目标为面向两盆植物有人值守原型的 `v0.1.0`。

M3 已完成设备端定向验收并收口，M4 整机联调可以启动。M3 的无动力台架结果及 M4 待验范围见 [Rev B 实物验收](hardware/rev-b/README.md#m3-c3-定向实物验收)。

Rev B 传感器全天采集，默认间隔为 5 分钟。Core 默认只在本地时间 05:00 至 23:00 允许自动灌溉。采集间隔和自动灌溉时段均可配置，边界与例外见[产品规范](docs/PRODUCT_SPEC.md#灌溉规则)。

## 快速开始

设备配网、仅更新应用固件及首次泵控联调步骤见[首次设备 Web 试用](docs/DEVELOPMENT.md#首次设备-web-试用)。

在 Windows 项目根目录双击 `Start-PlantHub.bat`。服务就绪后自动打开 [模拟器](http://127.0.0.1:8080/)，用 `Stop-PlantHub.bat` 正常停止。首次构建工具、示例配置及诊断方法见[模拟器使用说明](docs/DEVELOPMENT.md#windows-模拟器)。

### 固件和 Native 测试

准备 Git、pioarduino Core 6.1.18 和用于 Native 测试的 GCC。`PLATFORMIO_CORE_DIR` 指向本机正式工具链目录。在项目根目录使用 PowerShell 执行构建。依赖准备与版本见[开发指南](docs/DEVELOPMENT.md)。

```powershell
$plantHubPio = Join-Path $env:PLATFORMIO_CORE_DIR 'penv\Scripts\pio.exe'
& $plantHubPio run --disable-auto-clean -e planthub_rev_b
& $plantHubPio test -e native
```

硬件版本为 V0.1 Rev B。H0、H1、两路探头及 SHT31 组合联调已通过，双泵实际供水沿用 H2-25 台架证据。统一固件采用 GPIO4/5 高有效候选，每次启动暂停自动灌溉。新版带动力顺序、GPIO 电气验证及正式接线进入 M4，烧录及实物试验须由负责人授权。见 [H2 实物联调基线](hardware/rev-b/README.md#h2-实物联调基线)。

## 项目文档

- [架构、ADR 与 API](docs/ARCHITECTURE.md) · 模块依赖、存储职责及 REST 接口
- [产品与 UI 规范](docs/PRODUCT_SPEC.md) · 业务、数据口径、视觉基线及参考图
- [开发路线](docs/ROADMAP.md) · M0～M7 范围与阶段进度
- [开发约定](AGENTS.md) · 长期开发约束
- [变更记录](CHANGELOG.md) · 版本变更
