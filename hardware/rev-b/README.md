# PlantHub V0.1 Rev B 硬件基线

两张 EDA 图已导入并核对图面，正式 ERC 和整机通电验收待完成。ESP32-S3 N16R8 主控基础验收与首次烧录（H0）及本轮设备首次启用（H1）已通过。见 [H1 实物核验](#h1-实物核验)。

## 设备与供电

| 部位 | 器件 |
| --- | --- |
| 主控 | ESP32-S3 N16R8 与 44 针螺丝端子扩展板 |
| 采集 | ADS1115 四通道 16 位 ADC、两支 V1.2 电容式土壤湿度探头、GY-SHT31 |
| 执行 | YYNMOS-4 四路 MOS 驱动板、NKP-DC-S10B 12V 蠕动泵、385 型 12V 隔膜泵 |
| 供电及辅材 | 12V 3A 电源适配器、独立 5V 手机充电头、两脚机械自锁开关、面包板与杜邦线 |

主控 USB 供电为 5V，传感器为 3.3V。水泵独立使用 12V 电源，两脚开关串接动力正极，动力线路绕开面包板。信号地与动力地分开以驱动板有效隔离为前提。光照、液位、漏水和流量传感器当前未安装。DS3231 预留，当前不安装、不接线。无有效日期时间的设备行为见[产品规范](../../docs/PRODUCT_SPEC.md#时间与历史)。

## 板级配置

[BoardProfile](../../src/platform/esp32/board/BoardProfile.h) 是代码中物理 GPIO、I2C 参数及 ADC 通道的唯一配置来源。ADS1115 的 ADDR 接地，探头 1、2 依次使用 `soilAdcChannels` 中的通道。`pumpGpios` 依次对应蠕动泵和隔膜泵。其余泵、ADC、缺水、漏水及 RTC 接口由 `reserved` 常量记录。SHT31 地址以实物扫描为准。MOS 有效电平待实测，当前完整固件禁用两路水泵 GPIO 输出。

[PlatformIO 配置](../../platformio.ini) 复用 pioarduino 的 `esp32-s3-devkitc1-n16r8`。构建候选为 16 MiB Quad Flash 和独立的 8 MiB Octal PSRAM，使用 QIO Flash 与 `qio_opi` Arduino 内存组合。Flash 和 PSRAM 容量、USB 串口与烧录结果见 [H1 实物核验](#h1-实物核验)。模组丝印与器件类型随装配继续核对。

## Flash 布局

[partitions.csv](../../partitions.csv) 定义实际布局。引导程序和分区表位于首个 APP 之前。NVS 独立分配 20 KiB，OTA 元数据沿用 Arduino 引导镜像约定，两个 4 MiB APP 分区为后续 OTA 预留。Arduino 预编译 SDK 启用了 Flash 崩溃转储，沿用 Flash 末尾 64 KiB 系统分区。剩余数据区用于 LittleFS 历史。

LittleFS 使用标签 `spiffs` 和兼容子类型 `data,spiffs`，PlatformIO 文件系统类型指定为 `littlefs`。M2-A 关闭挂载失败后自动格式化，建立新文件系统须取得授权。H1 已验首次挂载与可用容量。后续核对 NVS 使用量、反复更新余量和多盆扩展需求。见[存储与发布](../../docs/ARCHITECTURE.md#存储与发布)。

## 图纸索引

| 图纸 | 文件及用途 |
| --- | --- |
| PH-EL-001 网络标签式原理图 | [EDA 电气设计主源](schematic/PH-EL-001.json) · [PNG 预览](schematic/PH-EL-001.png) |
| PH-EL-002 全导线电气接线图 | [EDA 派生视图](schematic/PH-EL-002.json) · [SVG 预览](schematic/PH-EL-002.svg) |
| PH-WR-001 全引脚实物接线图 | [PNG](wiring/PH-WR-001.png) · [SVG](wiring/PH-WR-001.svg) |
| PH-WR-002 面包板孔位图 | [PNG](wiring/PH-WR-002.png)，孔位以实物通断验证为准 |

修订时保持派生视图与电气设计主源一致。图纸或实物存在冲突时停止接线，先核对实物。

## 验收边界

待完成 ERC、扩展板通断、探头输出电压、MOS 有效电平、驱动板有效隔离及续流保护、开关直流额定值、电源短路及过流保护。经负责人授权后，先断开水泵动力电源，用测量仪器核实 MOS 极性和 GPIO4/5 两路控制输出。使用受控调试固件检查两路互斥、优先停止、硬件截止，以及上电、复位、掉电、受控 panic（双核、含 Flash 转储）、常规重启和 Flash 写擦期间的实际关停波形。确认安全条件后，再进行有人值守的水泵试验。当前固件保持两路输出禁用。

软件关泵依赖主控及 GPIO 仍能执行。欠压、绕过钩子的复位、主控完全失效或驱动器件短路须靠独立硬件保护。硬件评审应核实驱动输入的默认关断偏置，并验证与 ESP32 无关的超时断电路径能直接切断泵动力，保留可手动断电的措施。长期无人值守需单独验收这些硬件保护及稳定性。

## H1 实物核验

负责人通过 CH340 COM6 验收，过程采用 USB 供电，水泵、驱动板及动力电源均未接入。专用固件与恢复的正常固件均通过烧录哈希校验。两路水泵输出全程保持禁用，串口显示 `pump_output=DISABLED`、`pump_check=off`。GPIO 电气状态与关泵波形待后续实测。

| 项目 | 实测结果 |
| --- | --- |
| Flash 与 PSRAM | Flash 16,777,216 B，状态 `ESP_OK`。PSRAM 8,388,608 B，初始化成功。64 KiB 的两种数据模式读写抽检通过，全容量测试未执行。 |
| NVS | 首次启动应用报 `storage-unavailable`、配置和账本缺失、授权 `none`。人工授权并重启后，应用 `ready`、配置和账本 `loaded`、授权 `initialized`。 |
| LittleFS | 初始挂载为 `ESP_FAIL`，授权 `none`。确认新设备后独立授权格式化，挂载为 `ESP_OK`，授权 `complete`，可用 8,224,768 B。空闲状态下 USB 断电复电后，NVS 和 LittleFS 初始化状态保留，可用容量一致。 |
| 临时 AP | WPA2 AP 创建成功。Windows 客户端连入并向 `192.168.4.1` 发起 4 次 ping，全部收到回复。主动关闭成功，未写入 STA 配置。 |
| 恢复正常固件 | 恢复 `planthub_rev_b` 后启动及手动复位均为 `boot=ready`，配置和账本 `loaded`，NVS `initialized`，LittleFS `ESP_OK` 且 `fs_auth=complete`。初始化状态和基础配置在换回正常固件后保留，启动摘要未显示专用命令菜单。 |

### H2 部分验证与观察

空 I²C 总线扫描为 0 个设备、0 个总线错误。接入 ADS1115 后应答地址 `0x48`，扫描为 1 个设备、0 个总线错误。互换标称 3.3 V 与 GND 输入，A0、A1 分别读到 26,581 和 26,583 个原始码，固件估算电压为 3.322625 V 和 3.322875 V。A0、A1 的基础通信、采集及通道独立性通过。实际输入电压、绝对精度、A2、A3、土壤探头和 SHT31 待验。

- ADS1115 接地读数返回 `invalid`，实际有符号码和原因尚未确认。
- SHT31 未接入时报告 `communication-error`，日志包含 `ESP_ERR_INVALID_STATE`。待传感器接入后复核。
- 串口重开偶见少量启动乱码，后续通信正常。
- 恢复正常固件后，首次启动显示 LittleFS 可用 8,224,768 B，手动复位后为 8,220,672 B。减少 4,096 B 的原因未确认，挂载和初始化状态正常。

后续实物验证保留真实 STA 联网、断线重连、NTP、AP 自动到期关闭、实际历史读写和历史文件逐字节保留，以及初始化或写入中断后的恢复。传感器到位后，断电接线并复核 3.3 V、地线、GPIO8/9、I²C 上拉和地址，再进行探头输出测量、SHT31 温湿度及 CRC 核验和传感器标定。泵控、水路及两盆植物闭环按[验收边界](#验收边界)继续验证。现场操作见[开发指南](../../docs/DEVELOPMENT.md#首次存储初始化与-h1-诊断)。
