# PlantHub · 家庭智慧灌溉系统

PlantHub 面向家庭阳台，采用 ESP32-S3 在设备端运行。产品目标是通过手机、平板或电脑浏览器在家庭局域网内管理植物、查看环境和控制灌溉。

Windows 模拟器可在浏览器中配置植物、探头、水泵及分区，试用手动、定时、智能及顺序分组灌溉。Rev B 固件集成共享页面、临时 AP 配网和局域网管理员访问，设备首次 Web 验证待负责人放行。真实泵输出保持禁用。阶段状态及实物待验事项见[开发路线](docs/ROADMAP.md)。首个正式软件版本目标为面向两盆植物有人值守原型的 `v0.1.0`。

Rev B 传感器全天采集，默认间隔为 5 分钟。Core 默认只在本地时间 05:00 至 23:00 允许自动灌溉。采集间隔和自动灌溉时段均可配置，边界与例外见[产品规范](docs/PRODUCT_SPEC.md#灌溉规则)。

## 快速开始

设备端管理员设置、配网和仅更新应用固件步骤见[首次设备 Web 试用](docs/DEVELOPMENT.md#首次设备-web-试用)。

在 Windows 项目根目录双击 `Start-PlantHub.bat`。服务就绪后自动打开 [模拟器](http://127.0.0.1:8080/)，用 `Stop-PlantHub.bat` 正常停止。首次构建工具、示例配置及诊断方法见[模拟器使用说明](docs/DEVELOPMENT.md#windows-模拟器)。

### 固件和 Native 测试

准备 Git、pioarduino Core 6.1.18 和用于 Native 测试的 GCC。`PLATFORMIO_CORE_DIR` 指向本机正式工具链目录。在项目根目录使用 PowerShell 执行构建。依赖准备与版本见[开发指南](docs/DEVELOPMENT.md)。

```powershell
$plantHubPio = Join-Path $env:PLATFORMIO_CORE_DIR 'penv\Scripts\pio.exe'
& $plantHubPio run -e planthub_rev_b
& $plantHubPio test -e native
```

硬件版本为 V0.1 Rev B。H0 主控基础验收及 H1 本轮首次启用实物验收已通过，ADS1115 的 A0、A1 基础采集和通道独立性已完成 H2 部分验证。正式 ERC、其余传感器及标定、实际泵控安全和整机联调待验，两路水泵输出继续禁用。烧录和后续实物测试需项目负责人授权。见 [Rev B 实测结果](hardware/rev-b/README.md#h1-实物核验)。

## 项目文档

- [架构、ADR 与 API](docs/ARCHITECTURE.md) · 模块依赖、存储职责及 REST 接口
- [产品与 UI 规范](docs/PRODUCT_SPEC.md) · 业务、数据口径、视觉基线及参考图
- [开发路线](docs/ROADMAP.md) · M0～M7 范围与阶段进度
- [开发约定](AGENTS.md) · 长期开发约束
- [变更记录](CHANGELOG.md) · 版本变更
