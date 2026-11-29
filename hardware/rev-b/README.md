# PlantHub V0.1 Rev B 硬件基线

两张 EDA 图已导入并核对图面，正式 ERC 和整机通电验收待完成。负责人已完成 ESP32-S3 N16R8 主控基础验收和首次烧录，H0 通过。H1 首次启用及诊断步骤见[开发指南](../../docs/DEVELOPMENT.md#首次存储初始化与-h1-诊断)。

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

[PlatformIO 配置](../../platformio.ini) 复用 pioarduino 的 `esp32-s3-devkitc1-n16r8`。构建候选为 16 MiB Quad Flash 和独立的 8 MiB Octal PSRAM，使用 QIO Flash 与 `qio_opi` Arduino 内存组合。实际模组丝印、Flash 和 PSRAM 容量及类型、USB 接口与烧录设置须在实物验收时核对。

## Flash 布局

[partitions.csv](../../partitions.csv) 定义实际布局。引导程序和分区表位于首个 APP 之前。NVS 独立分配 20 KiB，OTA 元数据沿用 Arduino 引导镜像约定，两个 4 MiB APP 分区为后续 OTA 预留。Arduino 预编译 SDK 启用了 Flash 崩溃转储，沿用 Flash 末尾 64 KiB 系统分区。剩余数据区用于 LittleFS 历史。

LittleFS 使用标签 `spiffs` 和兼容子类型 `data,spiffs`，PlatformIO 文件系统类型指定为 `littlefs`。M2-A 关闭挂载失败后自动格式化，建立新文件系统须取得授权。M2 实测文件系统挂载及容量，并核对 NVS 使用量、反复更新余量和多盆扩展需求。见[存储与发布](../../docs/ARCHITECTURE.md#存储与发布)。

## 图纸索引

| 图纸 | 文件及用途 |
| --- | --- |
| PH-EL-001 网络标签式原理图 | [EDA 电气设计主源](schematic/PH-EL-001.json) · [PNG 预览](schematic/PH-EL-001.png) |
| PH-EL-002 全导线电气接线图 | [EDA 派生视图](schematic/PH-EL-002.json) · [SVG 预览](schematic/PH-EL-002.svg) |
| PH-WR-001 全引脚实物接线图 | [PNG](wiring/PH-WR-001.png) · [SVG](wiring/PH-WR-001.svg) |
| PH-WR-002 面包板孔位图 | [PNG](wiring/PH-WR-002.png)，孔位以实物通断验证为准 |

修订时保持派生视图与电气设计主源一致。图纸或实物存在冲突时停止接线，先核对实物。

## 验收边界

待完成 ERC、H1 的 Flash 与 PSRAM 容量复核、扩展板通断、探头输出电压、MOS 有效电平、驱动板有效隔离及续流保护、开关直流额定值、电源短路及过流保护。经负责人授权后，先断开水泵动力电源，用测量仪器核实 MOS 极性及两路控制输出。检查上电、复位、掉电、受控 panic（双核、含 Flash 转储）、常规重启、优先停止与 Flash 写擦交错时的实际关停波形。确认安全条件后，再进行有人值守的水泵试验。当前固件保持两路输出禁用。

软件关泵依赖主控及 GPIO 仍能执行。欠压、绕过钩子的复位、主控完全失效或驱动器件短路须靠独立硬件保护。硬件评审应核实驱动输入的默认关断偏置，并验证与 ESP32 无关的超时断电路径能直接切断泵动力，保留可手动断电的措施。长期无人值守需单独验收这些硬件保护及稳定性。

## H1 实物核验

- 当前 USB 唯一供电，无外接设备。先核对 COM6 状态、Flash、PSRAM、授权与挂载、空总线和临时 AP。查看诊断结果后再授权首次初始化。
- 传感器到位后先断电接线，核对 3.3 V、地线、GPIO8/9、I²C 上拉和地址。用 `I2C SCAN` 确认设备，再以 `SENSORS READ` 核对两个 ADS1115 通道原始值和估算电压、SHT31 温湿度和 CRC。先测探头输出电压再接 ADC，完成真实校准后才用于灌溉依据。
- 保持当前固件泵输出禁用。泵控阶段需另行授权，在无水泵动力的条件下以逻辑分析仪或示波器核验 GPIO4/5 和驱动输入，先实测有效电平。经确认的受控调试固件方可检查两路互斥、优先停止、硬件截止，以及上电、重启、panic、Flash 写擦期间的波形。得到安全证据后才接泵动力做有人值守试验。
