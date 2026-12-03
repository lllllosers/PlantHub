# 开发指南

## 工具链

项目统一使用 `pioarduino-core` 6.1.18。Windows 的 `PLATFORMIO_CORE_DIR` 指向本机工具链数据目录，正式 CLI 位于该目录的 `penv\Scripts\pio.exe`。以完整路径调用 CLI，保持全局 Python 和 pip 的解析路径。用 `--version`、`system info` 和同一环境的 `python -m pip check` 核对 Core、Python、路径和依赖。`pioarduino-core` 与官方 `platformio` 共享 Python 模块和 CLI 入口，同一专用环境只保留 `pioarduino-core`。工程配置使用相对路径，日常构建和项目库缓存统一保存在 `.pio/`。

固件平台、Native 平台和 Unity 的版本由 [platformio.ini](../platformio.ini) 固定。pioarduino 的版本清单固定 Arduino-ESP32 3.3.6、SDK 库包 `5.5.0+sha.f56bea3d1f` 和 Xtensa GCC `14.2.0+20251107`。库包标签用于标识分发包。S3 SDK 的 ESP-IDF 版本以 `esp_idf_version.h` 为准，当前为 5.5.2。[Arduino 发布说明](https://github.com/espressif/arduino-esp32/releases/tag/3.3.6)

Windows Native 测试使用 [WinLibs GCC](https://winlibs.com/) 或可用的 MinGW-w64 GCC。用 `where.exe gcc`、`where.exe g++`、`gcc --version` 和 `g++ --version` 核对测试终端实际使用的编译器。若测试程序出现 `0xC0000139`，用 `where.exe libwinpthread-1.dll` 核对运行库的搜索顺序，测试终端应优先使用同一套 GCC 的运行库。刚添加 `PATH` 时，重启 VS Code 或开发会话以继承新的环境。主机 GCC 与 Xtensa GCC 各自编译对应目标，项目源码统一使用 C++17。

阶段构建与验收统一使用上述 CLI。VS Code 可用于编辑，官方 PlatformIO IDE 扩展保持禁用。

## 工具安装权限

下载、安装和升级工具、扩展、Python 与虚拟环境、Core、平台、SDK、编译器及依赖由项目负责人手动操作。Codex 检查组件和兼容性、提供官方来源与具体命令、维护项目内工程配置，使用已具备的工具构建和测试。未经明确授权，禁止创建额外环境、调用安装工具或修改系统环境变量。

构建前核对 CLI 路径和 Core 数据目录、平台和工具包、实际编译器及 SDK 文件、测试依赖和 `PATH`。pioarduino 的归档、解包载荷及注册包分别位于 Core 数据目录下的 `dist/`、`tools/` 和 `packages/`。预检须检查实际载荷，例如 `tools/toolchain-xtensa-esp-elf/bin/` 中的编译器，以及 `tools/tool-esptoolpy/` 中的工具版本，同时核对 `packages/` 的注册状态和专用 Python 实际加载的 esptool。pioarduino 解析项目包时也可能启动安装流程。发现缺项或尚需注册时，由项目负责人在项目根目录的 PowerShell 手动补齐。

```powershell
$plantHubPio = Join-Path $env:PLATFORMIO_CORE_DIR 'penv\Scripts\pio.exe'
& $plantHubPio --version
& $plantHubPio pkg install -e planthub_rev_b -e native
```

优先复用同一工具链及项目库缓存。迁移时在目标目录重建 `penv` 并重新绑定含本机路径的工具。新环境通过固件冷构建及 Native 测试后，隔离旧根目录并复验，再由项目负责人确认清理。保留正式工具链与 `.pio/` 的有效缓存。

设备 Web 依赖 ADR-004 指定的 ArduinoJson 7，项目固定 `7.4.3`。若 `.pio/libdeps/planthub_rev_b/ArduinoJson/src/ArduinoJson.h` 缺失，由负责人在项目根目录手动安装。[ArduinoJson 7 安装说明](https://arduinojson.org/v7/how-to/install-arduinojson/) · [版本记录](https://arduinojson.org/v7/revisions/)

```powershell
$plantHubPio = Join-Path $env:PLATFORMIO_CORE_DIR 'penv\Scripts\pio.exe'
& $plantHubPio pkg install -e planthub_rev_b -l 'bblanchon/ArduinoJson@7.4.3' --no-save
```

## 构建与验证

固定平台 55.03.36 的联网检查以 `platformio` 查找 Python 发行包，导致已安装的同源 Core 被误判为缺失。本地兼容性修正仅将 `$env:PLATFORMIO_CORE_DIR\platforms\espressif32\builder\penv_setup.py` 的 Core 依赖键和固定版本判断改为实际发行包名 `pioarduino-core`，沿用原官方归档 URL、6.1.18 版本约束及其他依赖检查。原文件备份在同目录的 `penv_setup.py.planthub-55.03.36.original`。需要撤销时，停止构建，核对备份 SHA-256 为 `cb78243c9c732452303b2ea10dfa7ab91ae0bb516b146669fe4b3e7939a15c67`，再由负责人授权恢复原文件。重装固定平台可能覆盖本地修正，届时重新核对。

Windows 沙箱若无法创建 Core 目录的 `platforms.lock` 或启动 Xtensa，Codex 可通过单项沙箱外执行审批运行下方构建与测试。先核对现有工具及依赖，再按工具安装权限处理实际缺项。若 Native 报 `0xC0000139`，按[工具链](#工具链)核对 `libwinpthread-1.dll`，只在测试进程将正确的 MinGW `bin` 路径前置。

2026-12-02 定向实测发现 esptool 5.1.0 的动态进度在本机倒序绘制。负责人对照普通 Python 进度条、esptool 原生进度条及临时取消光标上移后的显示，定位到 `D:\DevTools\PlatformIO\packages\tool-esptoolpy\esptool\logger.py` 的 `else f"{self.ansi_line_up_pos1}"`。负责人将这一处分支改为 `else ""`，同目录保留原文件 `logger.py.planthub-progress.original`。模拟进度恢复单行刷新，实际 `verify-flash` 校验通过。需要撤销时，由负责人用同目录备份恢复原文件。

V02-A 曾在 PowerShell 重定向时因 GBK 无法编码进度字符中断烧录。恢复交互终端后重新烧录，独立 `verify-flash` 返回 `digest matched`。V02-C1 维护入口在项目内处理进度和 UTF-8 输出。烧录结果以退出状态和独立校验为准。

```powershell
$plantHubPio = Join-Path $env:PLATFORMIO_CORE_DIR 'penv\Scripts\pio.exe'
& $plantHubPio run --disable-auto-clean -e planthub_rev_b
& $plantHubPio test -e native
```

- `planthub_rev_b` 是统一设备固件，链接 Core、Application、传感器、FreeRTOS 泵控、NVS、LittleFS、时钟、Wi-Fi、设备 Web 与本地串口维护。构建工具提供 Flash 和静态 RAM 数据，动态内存、栈余量和 PSRAM 使用以实物测量为准。
- `native` 编译正式 `src/core/`、`src/application/`、可移植存储和网络时钟逻辑，运行 `test/native/` 下的 Unity 测试。`test_application/` 以模拟时钟、设备和存储验证两盆植物闭环及安全门控。`test_storage/` 注入持久化各阶段的结果，验证正式恢复决策。`test_network/` 验证连接退避、UTC 信任、历史确认和离线灌溉门控。真实 Wi-Fi、SNTP、NVS、LittleFS 和 FreeRTOS 的运行行为仍需上板验证。
- 两个环境都通过编译期断言核验 C++17。固件使用 `-std=gnu++17`，以支持 ESP-IDF 头文件的 `typeof` 和 FreeRTOS 的可变参数宏扩展。Native 使用 `-std=c++17` 验证可移植源码。固件构建须检查 APP 限额、Flash/RAM 和警告，使用框架分区工具核对 [分区文件](../partitions.csv) 及生成的表。主机测试须检查编译器、测试计数及实际编译的源码。
- 专用 Python 可执行 `-m unittest discover -s test/maintenance -v`，使用临时文件和模拟串口验证读取、校验、归档、进度输出及 USB 空白设备保护。Windows PowerShell 5.1 是实际一键入口使用的归档环境，有 PowerShell 7 时同步验证。
- 工具链迁移验收先执行 `& $plantHubPio run -e planthub_rev_b -e native -t clean` 清理两项构建产物，再运行上面的构建和测试，核对实际编译命令。保留 `.pio/libdeps/` 中的项目库缓存。
- 硬件候选配置及实物验收范围见 [Rev B 硬件基线](../hardware/rev-b/README.md)。烧录和实物试验按其中的授权约束执行。

## 首次存储初始化与 H1 诊断

统一固件通过 Arduino UART0 或 ESP32-S3 原生 USB Serial/JTAG（115200，LF）接受维护指令，一条一行。使用 `& $plantHubPio device monitor -e planthub_rev_b --port $plantHubPort`，由项目监视器配置默认启用本地输入回显。输入配网密码时避免共享录屏或导出终端记录。获准首次初始化时，仅用 USB 给主控供电，物理断开泵动力及驱动输入。正常升级及重新配网沿用现有数据。

| 指令 | 用途及条件 |
| --- | --- |
| `HELP`、`STATUS` | 查看命令，检查 Flash、PSRAM、泵控是否就绪与空闲、NVS、LittleFS、STA/AP 及 UTC。`WIFI SCAN` 给出当前扫描状态、结果数量、失败原因、SDK 错误或事件状态。N16R8 预期 Flash 16777216 B、PSRAM 8388608 B。泵控状态来自固件内部。 |
| `RESOURCE STATUS` | 按需读取 ELF 标识、复位原因代码、运行毫秒数、loopTask/ph-nvs/ph-pump 栈容量及本次任务历史最小剩余字节、内部及 PSRAM 的 8 位堆、NVS 条目和请求账本。不可用项用 `-` 或 `unavailable`。 |
| `PSRAM TEST` | 空闲时抽检 64 KiB 两种数据模式，预期 `OK PSRAM TEST bytes=65536 patterns=2`。 |
| `I2C SCAN`、`SENSORS READ` | 空闲时检查 ADS1115 `0x48`、SHT31 `0x44`、两路 ADC 原始码及估算电压、温湿度及 CRC。 |
| `AP START <自选 WPA2 密码>`、`AP STOP` | 空闲时开启临时配网热点，密码为 8～63 个可打印 ASCII 字符。开启会暂停自动灌溉，返回热点名称及本次配网码。热点十分钟到期，新配置获址后自动关闭，也可主动关闭。 |
| `PROVISION NEW STORAGE` | 仅在负责人已确认设备从未投入使用、动力断开、泵控空闲、自动暂停且应用报告 `storage-unavailable` 时使用。预期 `OK NVS AUTHORIZED; REBOOT TO INITIALIZE`，按 RST 后核对授权从 `initializing` 到 `initialized`，应用进入 `ready`。 |
| `FORMAT NEW LITTLEFS` | 仅在负责人确认历史分区从未使用或正在接续同次初始化时使用，且须泵控空闲、自动暂停。预期 `OK LITTLEFS READY`，随后核查 `fs_auth=complete`、挂载 `ESP_OK` 及可用字节。 |

LittleFS 首次操作逐段确认历史分区完全为擦除态，再将 `pending` 授权可靠写入 NVS。非空但未挂载、授权记录不可读、已有可挂载数据或已完成的分区均受保护。遇到 `fs_auth=pending`，确认是同一次授权操作后方可续办。已可挂载时只补记完成，若报告授权读写失败，按 RST 重启复查。挂载失败进入诊断，常规启动始终保留历史数据。

### 读取、烧录与备份维护

从仓库根目录用 PlatformIO 专用 Python 执行 `tools/PlantHub-Esptool.py`，其余参数沿用 esptool 5.1.0。交互终端通过回车在当前行更新，重定向时按 10% 记录静态进度。可在 esptool 参数前加 `--static-progress`。标准输出和错误输出使用 UTF-8，退出码及错误信息由 esptool 保留。入口自行接管进度，无需修改 SDK 的 `logger.py`。写入或读出后可用同一入口的 `verify-flash` 独立核对 Flash 摘要。

本地归档按用途存放。设备备份放在 `backups/设备备份/<主控编号>/`，01 号主控的完整 Flash 归档位于 `v0.1.0-20261202/`。固件归档位于 `backups/固件归档/<版本>/`。实物验收归档包括 `v0.1.0/`、`v0.2.0-dev.1/` 和 `v0.2.0-dev.2/`。故障诊断归档位于 `backups/故障诊断/`。主要归档附本地 `备份说明.txt`，固件归档另有 `SHA256SUMS.txt`。dev.2 沿用实测原始产物和原校验清单，归档说明保留构建时记录，最新状态以[实物验收记录](../hardware/rev-b/README.md#v02-b-定向实物验收)为准。

负责人提供的整理清单还列出 `20261201-基础联调通过/` 和 `20261201-正式实物验收前/`。V02-C1 只读盘点当前工作区的 `backups/`，未找到这两个目录，历史归档状态仍未核实。

**一键完整设备备份。** 获准维护时，先暂停灌溉并断开水泵动力及驱动连接，仅保留主控 USB。双击项目根目录的 `Backup-PlantHub.bat`，按提示选择 COM 口、核对编号、设备 MAC 与软件版本。运行分区和源码身份未知时可留空。已有 PlatformIO 环境即可运行，使用系统自带的 Windows PowerShell 5.1 归档。可从命令行传入 `--port COM编号 --baud 460800`，默认 460800。

工具在同一串口会话逐段读取 16 MiB Flash，再从设备独立计算全片摘要并与落盘文件核对，随后计算 SHA-256 和调用归档。读取和校验期间保持下载模式。长度、摘要及归档全部核验后，工具才请求正常重启。检查主控是否重新在线及自动暂停。流程失败时保留本次临时现场，并报告失败环节及已取得的结果。若中途已进入下载模式，保持泵动力断开，先检查连接、波特率和临时文件。重启失败时可先核查已经显示的有效归档，再人工核对设备状态。

**手动读取和已有文件归档。** 现场已遇到 921600 读取中断。需要分开读取和校验时，建议用 460800，读取带 `--after no-reset-stub`，独立校验使用 `--before default-reset --after no-reset-stub`。校验前保持下载模式，避免设备业务运行期间变动持久化内容。全部完成后再正常重启。用 Windows PowerShell 5.1 或 PowerShell 7 调用现有归档入口，传入现场核对的设备编号、软件版本和备份类型。

```powershell
.\tools\Save-PlantHubBackup.ps1 -SourceFile '.pio\待归档.bin' -DeviceNumber 1 -Version 0.2.0-dev.2 -BackupType full-flash
```

完整 Flash 和 APP 分区写入 `backups/设备备份/01号主控/v版本-YYYYMMDD/`，转储用 `-BackupType coredump -FaultName <故障名称>` 写入 `backups/故障诊断/YYYYMMDD-故障名称/`。文件名按类型给出，重复归档顺延 `-02`、`-03`。可传 `-ExpectedSha256`、`-RunningPartition` 和 `-SourceCommit`，未提供的运行分区和源码字段标记为未知。脚本按 Rev B 大小校验源文件，在目标目录同级写入临时副本、复核 SHA-256 并生成中文说明及校验清单，再发布新目录。源文件始终保留，失败可检查临时现场。旧位置的归档继续原位查阅。设备备份、故障诊断和个人数据保留在 Git 忽略目录。

### 分级备份与恢复

| 级别 | 范围与用途 |
| --- | --- |
| 配置备份 | 植物、探头、水泵、标定、绑定关系及灌溉规则等重要配置，用于保留和恢复设备设置。 |
| 业务数据备份 | 按需保存配置、历史及必要的持久化状态，用于兼容设备迁移和业务数据恢复。 |
| 完整 Flash 备份 | 保存完整闪存，用于重大变更、底层维护和灾难恢复。 |

现阶段沿用已实现的 USB 读取和本地归档工具。根据配置变化、数据价值和操作风险选择备份范围与频率。普通 OTA 的完整 Flash 备份按需执行。网页配置导出与导入、历史 CSV 导出及业务数据包备份恢复见[开发路线](ROADMAP.md#首版延期范围)。

配置恢复前须核验硬件绑定、存储格式兼容性和灌溉安全状态，核对并保留当天已用额度。额度状态无法可靠确认时继续暂停，待核实后处理。恢复后保持自动暂停，由用户检查并确认后主动恢复。

### 发布构建与候选安装包

从 `v0.2.0` 起，每次正式发布按适用硬件同步交付 USB 首次安装包、OTA 升级包、SHA-256 校验清单，以及中文发布、安装和升级说明。本地保留对应构建的 BIN、ELF、MAP 和校验信息。同一版本、同一硬件的两包应用镜像须逐字节一致。空白主控可以用对应的 USB 包直接安装最新兼容的正式版本。已有设备按发布说明核验升级路径、数据格式和硬件兼容性。

`v0.2.0` 已使用正式构建完成 01 号主控定向实物验收。附注 Tag 指向发布收口提交，并记录实际构建源码 `ea7bc33f398ec631e6f99ec6e9a95a101783918c` 及固件校验值。构建提交之后只更新文档。发布及复核使用原始的 USB、OTA ZIP，验收状态更新反映在外层中文发布说明及对应校验清单。见[正式构建核验](ROADMAP.md#v020-正式构建核验)及 [GitHub Release](https://github.com/lllllosers/PlantHub/releases/tag/v0.2.0)。

按[工具安装权限](#工具安装权限)预检后，从已提交的正式版本源码执行以下命令。打包版本须与应用描述符一致，网页「当前软件版本」读取同一描述符。

```powershell
$plantHubPio = Join-Path $env:PLATFORMIO_CORE_DIR 'penv\Scripts\pio.exe'
$plantHubPython = Join-Path $env:PLATFORMIO_CORE_DIR 'penv\Scripts\python.exe'
& $plantHubPio run --disable-auto-clean -e planthub_rev_b
if ($LASTEXITCODE -ne 0) { throw 'Rev B 构建失败' }
& $plantHubPio run --disable-auto-clean -e planthub_rev_b -t release_layout
if ($LASTEXITCODE -ne 0) { throw '烧录布局导出失败' }
& $plantHubPython .\tools\PlantHub-Release.py --version 0.2.0
```

`release_layout` 从实际 PlatformIO 烧录配置导出源码提交、镜像路径、地址和摘要。`--check-build` 仅做离线核验。打包分别在 `backups/固件归档/v版本/` 和 `release/v版本/` 生成固件档案、两个 ZIP、校验清单及正式版本的中文 `RELEASE-NOTES.md`。同版本重复生成使用顺序后缀。先核对外层 `SHA256SUMS.txt`，再解包。两包应用 BIN 逐字节相同，版本和 ELF 指纹须匹配正式构建。

| Rev B 首次安装写入项 | 起始地址 | 上界（不含） |
| --- | ---: | ---: |
| ESP32-S3 Bootloader | `0x000000` | `0x008000` |
| 分区表 | `0x008000` | `0x009000` |
| 初始 OTA 数据 `boot_app0.bin` | `0x00E000` | `0x010000` |
| 应用 APP0 | `0x010000` | `0x410000` |

USB 包面向 ESP32-S3-DevKitC-1-N16R8 空白主控。解包后用专用 Python 运行 `plant_hub_install.py --check` 离线检查，获准实物操作时再明确选定本地 `--port COM编号`。核对开发板标签并断开水泵动力和驱动输入。入口在同一串口会话检查芯片、16 MiB Flash 和全片擦除状态，确认后只写表中四项，独立校验成功才重启。若读取失败、Flash 非空或安装中断，保留现场走另行授权的救援流程。首次启动按[首次存储初始化](#首次存储初始化与-h1-诊断)完成 NVS 授权、重启、LittleFS 初始化及配网。已使用的设备采用 OTA 升级包。

### HW04 转储只读取证

HW04 的原始 64 KiB Flash Core Dump 已只读保全，见 [离线核验结论](../hardware/rev-b/README.md#m3-c2-r1-实物阻断)。以下取证步骤留作后续独立授权使用。复位后仍可能留有转储，也可能因空间不足、转储失败或后续 panic 覆盖而不可用。先保全现场，在获准后仅 USB 供电并断开 12 V 及 MOS 控制线。核对设备与串口。手动按住 BOOT 并轻按 RST 进入 ROM 下载模式会复位主控，丢失当前易失状态。以下命令保持下载模式，esptool 可以在 RAM 运行读出桩，只读取 `0xFF0000` 起的 `0x10000` 字节。

```powershell
$plantHubPython = Join-Path $env:PLATFORMIO_CORE_DIR 'penv\Scripts\python.exe'
$plantHubPort = Read-Host '输入已核对的串口'
$plantHubDevice = Read-Host '输入主控编号，例如 01'
$plantHubStage = Read-Host '输入本次阶段，例如 M4'
$plantHubElfHash = Read-Host '输入设备当前 ELF 哈希前 8 至 16 位'
$tempDump = [IO.Path]::GetTempFileName()
& $plantHubPython .\tools\PlantHub-Esptool.py --chip esp32s3 --port $plantHubPort --before no-reset --after no-reset read-flash 0xFF0000 0x10000 $tempDump
if ($LASTEXITCODE -ne 0 -or (Get-Item -LiteralPath $tempDump).Length -ne 65536) { throw "转储分区读取不完整，保留现场文件 $tempDump" }
$backup = & .\tools\Save-PlantHubBackup.ps1 -SourceFile $tempDump -DeviceNumber $plantHubDevice -Stage $plantHubStage -FirmwareHash $plantHubElfHash -BackupType coredump
$backup
$dump = $backup.Path
```

保留原始分区文件、对应固件和哈希清单。转储及分析输出可能含请求数据和栈内私有信息，统一存放于 Git 忽略的本地证据目录。以下命令通过已安装的 `esp-coredump` 1.18.1 离线核对声明长度、ESP32-S3、CRC32、ELF Core 封装及可用的应用哈希 note。结合异常任务、程序计数器和现场日志判断关联。出现全擦除态、缺失或校验失败时保留原始文件并记录结果。离线分析达到足以指导验证的结论即可结束。

```powershell
$elf = Read-Host '输入与转储对应的归档 firmware.elf 路径'
& $plantHubPython -c "import sys; from esp_coredump.corefile.loader import ESPCoreDumpFileLoader; d=ESPCoreDumpFileLoader(sys.argv[1]); assert d.target=='esp32s3'; d.create_corefile(sys.argv[2]); print(d.target, d.core_src.header.tot_len, d.core_elf_file)" $dump $elf
```

### M3-C3 定向实物验证

2026-12-01 已完成 M3-C3 定向实物验收。验收镜像沿用功能源码提交 `b54d0d480484afd4226045b348828c62c4221ab6` 的 `planthub_rev_b` 正式构建。仓库根目录下 `backups/固件归档/v0.1.0/` 在本地保留 `firmware.bin`、`firmware.elf`、`firmware.map` 和 `SHA256SUMS.txt`。已验收 BIN 为 **1,407,040 B**，SHA-256 为 `75355fa3d81232bf4497ee7bb8c377069c36f0f3efcff5692c1b3abc2644e9d0`。启动后 `RESOURCE STATUS` 的 ELF 标识以 `a27107f772f8112b` 开头。实测结果与保留事项见 [M3-C3 实物验收记录](../hardware/rev-b/README.md#m3-c3-定向实物验收)。以下清单供后续升级与定向复验使用。

1. **升级与数据接续。** 经最终核验及负责人授权，先留存升级前的配置、标定、账本与历史核对值，并确认现有数据备份可恢复。只用 USB 供电，断开 12 V 动力及 MOS 控制线。用 `Get-FileHash -Algorithm SHA256` 核对归档 BIN。使用下节的 `esptool write-flash` 步骤，代入已校验的归档 BIN 与实际启动槽的偏移。原分区 `app0` 为 `0x10000`，`app1` 为 `0x410000`。只写实际 APP 槽，保留 NVS、LittleFS 和分区表。启动后核对 ELF 标识、已存 Wi-Fi、配置、标定、旧历史和额度日期与累计值，确认全局自动暂停。
2. **HW01 扫描。** 家庭 Wi-Fi 在线时用 `AP START` 开启临时热点。手机访问 `192.168.4.1`，检查自动扫描、手动重扫、SSID、信号与加密状态，短暂离开再连接热点后确认查询恢复和手输入口。用 `AP STOP` 结束并确认家庭 Wi-Fi 保持可用。异常时记录串口 `STATUS` 的 `WIFI SCAN` 行，避开凭据。
3. **单区、HW03 分组与稳定性。** 先在动力隔离下核对单区自然截止、全局人工停止和 50/100 mL 分组顺序。确认先结算前一分区再进入下一分区，两个输出不同时启用。以 `RESOURCE STATUS` 记录启动、空闲、连续结算和查看历史分页、分区规则及诊断后的任务栈最小余量、堆和账本状态。对照请求、分组、执行编号、历史和额度。获准带动力后，在有人值守且可立即断开 12 V 的条件下，使用已标定水路短时复验供水和停止。
4. **定时与智能展示。** 手机及电脑核对首页计划摘要、分区定时时刻和剂量，以及智能湿度、低湿次数、采样和冷却状态。检查暂停、执行、结算和断线时的显示。仅在手动路径通过并获准后，恢复自动并用小剂量核对实际启动记录。
5. **异常恢复与防重复。** 在同一标签页短时断网或刷新后确认原请求编号仍可查询，结果未确认时保留操作限制，同一编号重试不增加执行或历史。若需复验执行中重启，由负责人在动力隔离下授权一次受控测试，核对重启后的自动暂停、故障锁定、保守结算和原请求结果。

出现异常重启、栈保护、资源耗尽、可靠保存失败或未知输出时停止本轮试验，保全时间点、资源状态、请求编号和日志。栈高水位记录本次任务历史最小剩余字节，包含读取路径自身的栈使用。此前通过的 H2-25 台架项目继续有效。HW04 的首次具体触发函数和 HW03 偶发异常原因仍未确认，整改效果以本轮实物结果为准。

## v0.1.0 固件安装与更新

发布附件 `PlantHub-v0.1.0-planthub_rev_b-app.bin` 是 `b54d0d480484afd4226045b348828c62c4221ab6` 的原验收应用镜像。已运行该固件的设备无需重烧。附件适用于已具备匹配 Rev B 分区布局和引导组件的设备。

- **已有 Rev B 设备。** 经负责人授权，先确认备份可恢复，核对分区和实际启动槽。以 `SHA256SUMS.txt` 核对下载的 BIN。仅 USB 供电，断开 12 V 动力和 MOS 控制线。按[首次设备 Web 试用](#首次设备-web-试用)中的 `write-flash` 步骤换用已核验的发布 BIN，`app0` 为 `0x10000`，`app1` 为 `0x410000`。保留 NVS、LittleFS、引导程序和分区表。启动后核对 ELF 标识前缀 `a27107f772f8112b`、原配置、历史及全局自动暂停。
- **空白 ESP32-S3-DevKitC-1-N16R8。** 本版归档提供应用 BIN。首次完整烧录需要引导程序、Rev B 分区表、引导初始化数据和应用镜像。经单独授权，在同一工作区使用 `v0.1.0` 标签的源码及[项目工具链](#工具链)，保持 USB 单独供电并断开 12 V 动力和 MOS 控制线。按[构建与验证](#构建与验证)设置 `$plantHubPio` 并构建 Rev B 固件。将 `$plantHubPort` 设为已核对的串口，核对分区和目标后，使用 `& $plantHubPio run --disable-auto-clean -e planthub_rev_b -t upload --upload-port $plantHubPort` 由 PlatformIO 完整写入。该本地构建需按新设备流程核验。随后按[首次存储初始化](#首次存储初始化与-h1-诊断)分别授权初始化 NVS 和 LittleFS，再配网、标定和联调。

## 网页固件升级与 USB 救援

已运行兼容网页 OTA 固件的 Rev B 设备，在可信家庭网络打开「设置 → 固件升级」，选择对应版本 OTA 包中已校验的应用 BIN。等待上传、校验及重启，再核对设备报告的版本、ELF 标识、运行槽和数据接续。设备保持自动暂停，由用户检查后恢复。首版 `v0.1.0` 的网页没有 OTA 入口，经负责人授权后使用同一应用 BIN 做 USB 应用分区更新。先核对实际启动槽、Rev B 分区布局及备份，再按[首次设备 Web 试用](#首次设备-web-试用)的方式只更新该应用槽并独立校验。保留 Bootloader、分区表、`otadata`、NVS 和 LittleFS。

USB 救援须单独授权。先断开泵动力和控制线，确认目标主控及备份可恢复。正常设备按网页或串口确认运行槽，有条件时同时核对引导选择。无法启动时保全 APP 槽和 `otadata`，检查实际镜像及引导选择，`app0` 偏移 `0x10000`，`app1` 偏移 `0x410000`。仅覆盖 APP0 不会改变仍有效的 APP1 启动选择。确需重置选择时，先将已核验可用镜像写入并校验 APP0，再按授权擦除 `otadata` 的 `0xE000–0xFFFF`。当前分区无 factory 槽，空 `otadata` 由 Bootloader 选择 APP0。保留 NVS、LittleFS、Bootloader 和分区表。恢复启动后核对实际版本、运行槽、配置、历史及自动暂停。

## 首次设备 Web 试用

1. 独立审查及负责人授权后，仅用 USB 供电，断开 12 V 动力并拔下 MOS 控制线。核对实际运行槽及分区布局。以下命令只适用于确认从原 Rev B `app0`（`0x10000`）启动的设备。其他槽先核对实际地址，只更新相应应用镜像。保留原分区、NVS、LittleFS 和已存 Wi-Fi。升级禁止全片擦除、`uploadfs` 及首次初始化命令。

   ```powershell
   $plantHubPio = Join-Path $env:PLATFORMIO_CORE_DIR 'penv\Scripts\pio.exe'
   $plantHubPython = Join-Path $env:PLATFORMIO_CORE_DIR 'penv\Scripts\python.exe'
   $plantHubPort = Read-Host '输入已核对的 ESP32 串口'
   & $plantHubPio run --disable-auto-clean -e planthub_rev_b
   if ($LASTEXITCODE -ne 0) { throw 'Rev B build failed' }
   & $plantHubPython .\tools\PlantHub-Esptool.py --chip esp32s3 --port $plantHubPort write-flash 0x10000 .pio/build/planthub_rev_b/firmware.bin
   if ($LASTEXITCODE -ne 0) { throw 'Application update failed' }
   ```

2. 已联网设备直接用同一家庭局域网客户端打开设备 IP，核对原配置、账本、历史、泵控状态及 NTP。新设备或原 Wi-Fi 不可用时，用串口 `AP START` 开启热点，连接热点并打开其 IP，扫描并选择 2.4 GHz 网络，再填 Wi-Fi 密码和本次配网码。隐藏网络或未扫到时可手动填写 SSID。结果由配网页和串口反馈，新 STA 获址后热点关闭，随后切回家庭网络。已联网且只需换网时，也可从 Web 设置提交 Wi-Fi 配置，或用相同临时 AP 流程。
3. 首次联调将两个分区的自动模式都设为「关闭」，保持全局自动暂停。设备每次启动都会暂停自动；手动通过后才能按计划恢复。Web 依次配置两路土壤探头及干湿参考、两路泵的流量与时限、分别绑定泵和代表探头的分区，以及各自的植物与探头。填写保守的单次及每日上限。参考值和通道见 [H2 实物联调基线](../hardware/rev-b/README.md#h2-实物联调基线)。
4. NTP 就绪后逐路发起符合时限和限额的短时手动灌溉，用万用表核对 GPIO4/5 的启停电平及另一通道保持关闭。分别测试自然截止和全局停止，在 Web 核对状态、历史和结算。断电接入候选 MOS 控制线后重复无泵验证，记录控制端静态电压及电流。万用表无法验证的瞬态波形保留为待验项目。
5. 经负责人另行确认，接入一台水泵和安全水路进行有人值守的短时灌溉，确保可立即切断 12 V，之后再试另一路。验证手动灌溉、停止、历史和额度后，再受控验证定时、智能及手动分组。失去动力断开条件或发现异常导通时停止试验。访问限可信家庭局域网。

H2-25 已完成基础带动力台架联调，M3-C3 已完成无动力定向验收，M4 已完成家庭阳台两盆整机功能验收。正式电气连接及新版双泵带动力分组顺序的验证边界见 [M4 阳台整机验收](../hardware/rev-b/README.md#m4-阳台整机验收)。

### V02-B 配置回退边界

从 `0.2.0-dev.1` OTA 升级时继续读取现有配置、账本、Wi-Fi 和 LittleFS 历史。旧每日规则在内存中按每天解释，启动不会重写配置。待确认启动期间维持配置编辑互锁，保留现有启动确认及自动回滚条件。上线后自动灌溉保持暂停，现场检查后主动恢复。

01 号主控已通过 `dev.1 APP0 → dev.2 APP1 → dev.1 APP0 → dev.2 APP1` 网页 OTA。主动降级时尚未保存非每日规则，配置仍为 PHCF v1。故障自动回滚、PHCF v2 下异常恢复及 USB 救援保留至 V02-C 实测。实测使用原归档 BIN。见[实物验收记录](../hardware/rev-b/README.md#v02-b-定向实物验收)。

保存任一非每日规则后，选中的配置成为 PHCF v2，`0.2.0-dev.1` 会因格式不兼容拒绝灌溉。退回旧版前，在新版中暂停自动灌溉，移除所有非每日规则或经确认改为每日，保存后重新核对规则再降级。此时选中的配置恢复 PHCF v1，其他业务数据继续使用原格式。应用分区回退本身不会切换 NVS 配置；已有 v2 时若意外启动旧应用，应恢复可读 v2 的固件并保留原存储，等待进一步处置。

### V02-C1 OTA 恢复核查与实物计划

软件侧核查了上传前缀、完整长度和 SDK 镜像验证。接收中断会中止备用槽写入，只有完整校验后才更新 `otadata`。启动进入 `PENDING_VERIFY` 时保持维护互锁，应用在泵已关闭、暂停可靠保存、业务就绪且历史卷挂载后确认新槽。启动检查超时且有可回滚槽时由应用请求回滚。确认之前复位的自动回滚由支持此功能的 Bootloader 处理。APP0 和 APP1 分别位于 `0x10000`、`0x410000`，`otadata` 的两扇区保存启动序号与状态。回退应用槽保留 NVS 所选快照和 LittleFS。见[ESP-IDF 5.5.2 OTA 状态与回滚](https://docs.espressif.com/projects/esp-idf/en/v5.5.2/esp32s3/api-reference/system/ota.html#app-rollback)。

候选包的 Bootloader 为 20,224 B，SHA-256 为 `d4de4a82b5bb75231586e500ab80a1037303117de73babc8bf62276ef307b6da`。按 PlatformIO 的镜像参数从 SDK `bootloader_qio_80m.elf` 离线转换得到同一 BIN。SDK 构建配置启用 `CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE`，该 ELF 反汇编的启动选择函数包含等待确认状态转为终止、初次启动状态转为等待确认的写入路径。只读比对 01 号主控已知归档时，开头同长度的 Bootloader 字节与候选 BIN 一致。本轮证据覆盖候选及历史归档，现机 Bootloader 与实物回退结果待授权核验。

| 验收目标 | 设备与现场条件 | 通过条件 |
| --- | --- | --- |
| 首次安装 | 空白或负责人确认为可用于初始化的备用 Rev B，仅 USB 供电并断开泵动力及驱动输入 | 尺寸、芯片、全片空白检查和四项独立校验通过。确认 APP0、授权初始化和首次配网。 |
| 正式镜像正常升级与数据接续 | 01 号主控定向实物验收已通过 | 从 `0.2.0-dev.3` APP0 网页 OTA 至 `0.2.0` APP1，见[正式实物验收记录](../hardware/rev-b/README.md#v020-正式实物验收)。PHCF v2 异常恢复仍待备用主控验证。 |
| 非法或中断上传 | 优先用已备份的备用主控，先验证存在可用版本并断开泵动力及驱动输入 | 非法 BIN 和受控中断均无启动槽切换，重启仍使用原应用，数据可读。 |
| 自动回滚 | 只用已备份的备用主控，断开泵动力及驱动输入，保留已确认的回退槽 | 分别观察启动未确认即复位及启动检查失败。串口和网页核对回退槽、版本、指纹、暂停及数据。 |
| PHCF v2 异常恢复与 USB 救援 | 在已备份的备用主控验证，断开泵动力及驱动输入 | 旧版拒读 v2 后，按实际槽恢复可读 v2 的应用并核对配置。必要时经单独授权修复 `otadata`。核对 NVS 和 LittleFS 的原数据可读。 |

需要故障注入时另行构建，仅用于授权的备用机测试。独立命名，记录源码、启动目标及 SHA-256，和正式发布镜像分开保管。故障恢复的实际结论以后续实物记录为准。

## Windows 模拟器

在项目根目录双击 `Start-PlantHub.bat`。脚本检查 PATH 上已有的 CMake（3.16 及以上）、支持 C++17 的 MinGW-w64 GCC 及 `mingw32-make.exe`，按需编译独立主机目标，服务就绪后打开默认浏览器。默认地址为 `http://127.0.0.1:8080/`。若缺工具，由项目负责人按[工具链](#工具链)准备现有 GCC，并从 [CMake 官网](https://cmake.org/download/)准备 CMake 后加入 PATH。模拟器运行只需要构建后的主机程序及仓库的 `frontend/` 资源。

- 双击 `Stop-PlantHub.bat` 正常退出。运行中关闭会先停虚拟泵并保存结算和自动暂停，再退出。普通空闲关闭保留已保存的自动状态。浏览器关闭后服务继续运行。
- 默认运行目录为 `data/simulation/`。首次运行在该目录尚不存在时初始化龟背竹与绿萝。两个分区的模拟校准流量均为 600 mL/min，单次限额 150 mL、每日限额 450 mL。分区自动模式默认关闭，模拟采集每 2 秒、首页每 5 秒刷新。可从 40 mL 的手动请求开始体验约 4 秒的运行过程。
- 业务配置、额度、自动暂停、请求凭据及 CSV 历史保存在运行目录。设置页的模拟输入仅在当前进程生效。模拟历史暂由试用者按需归档，服务保留已有文件。初始化过程中断可用 `Start-PlantHub.bat -Initialize` 续办。遇到已有运行数据缺失或损坏时先检查设置页诊断和原始文件。另开试用可用 `-DataDirectory` 指定独立目录。
- 端口占用时可用 `Start-PlantHub.bat -Port 8081`，停止时传入相同的 `-Port`。重复启动会提示已有实例。构建产物与启动日志位于 `.pio/build/simulator/`。

### 浏览器业务操作

1. 打开「植物」。可添加一盆暂未绑定探头或分区的植物。新增探头需要空闲逻辑通道，保存后可在植物编辑中绑定。启用、停用和删除按现有关系校验。若探头仍代表一个分区，先在「分区与规则」中清除或替换它。
2. 打开探头的「标定」。输入 ADC 整数或将电压换算为最近的 ADC 整数，也可点击采集干点、湿点。采集等待更新且有效的原始读数。预览后保存并等待下次采样。
3. 在「灌溉 → 水泵管理」设置流量与运行时限。可先填量杯收集量和标定时长，点「计算流量」再保存。在「分区与规则」选择水泵、设置额度及自动模式，从植物页完成分区关联。
4. 在「手动灌溉」选择通过当前限制检查的快捷水量，或输入水量并查看预览。服务确认后可查看执行、结算及历史。结果暂无法确认时先核对历史和设备状态。在「灌溉分组」按成员顺序设置每区剂量。全局停止会取消未执行成员并保留自动暂停，恢复入口和故障解除各自独立。
5. 定时试用可设置接下来几分钟内的时刻与剂量，并核对「设置」中的允许时段。智能试用先选择已启用植物的代表探头，设置阈值、连续次数、剂量和冷却，再在设置中降低对应模拟通道湿度。模拟采集状态可切到缺测、失败或无效，只有有效低湿度样本能满足触发条件。
6. 可在设置中用 1、4 或 10 倍速度推进同一模拟时间轴。调度、采样、水泵期限和 UTC 同步推进。正常退出保存模拟 UTC，重启采用保存时间与 Windows 时间中较晚者，并恢复 1 倍速度。异常退出可能回到最近一次正常关机时间，原有日期、额度和请求保护仍生效。
7. 「设置」支持按项或分类恢复系统默认值。确认窗对比当前保存值和默认值，影响自动条件时会先可靠暂停。分区规则也可单独恢复连续低湿采样次数。恢复后会重新读取保存值，其他尚未提交的表单修改仍留在页面。

以下命令可单独编译主机目标。

```powershell
cmake -S simulator -B .pio/build/simulator -G 'MinGW Makefiles' -DCMAKE_BUILD_TYPE=Release
cmake --build .pio/build/simulator --parallel 4
```

## Git 与版本

`main` 为长期主分支，按完整版本或重大建设目标开设短期英文分支。普通修复可在现有任务中完成。验收后，经项目负责人授权合并及清理分支。提交说明使用简体中文，开发进度记入 [ROADMAP.md](ROADMAP.md)，版本变更记入 [CHANGELOG.md](../CHANGELOG.md)。禁止擅自改写历史、删除正式发布记录或清理用户未提交工作。

硬件与软件分别管理版本。软件采用 `MAJOR.MINOR.PATCH`，MAJOR 用于重大版本及兼容性变化，MINOR 用于新增功能及阶段性能力扩展，PATCH 用于问题修复、性能及稳定性优化。正式 Tag 使用 `vMAJOR.MINOR.PATCH`。目标正式版本发布前，按需使用 `dev.N` 开发候选标识。开发 Tag 按验收归档需要创建。

`v0.2.0` 发布后，常规修复使用 `v0.2.1`、`v0.2.2` 等修订版本，较大功能扩展使用 `v0.3.0` 等次版本。已有 `v0.1.0`、`v0.2.0-dev.1`、`v0.2.0-dev.2` 和 `v0.2.0-dev.3` 的命名及归档按原记录保留。包括 `0.x` 在内，各版本仍须核对实际硬件与数据兼容性，并在发布说明中明确支持范围。

发布前核对软件版本、应用描述符、Git Tag 所指源码、发布包名称、本地固件归档及发布说明。版本标识须一致，包内镜像须与归档的实际构建一致。

提交前运行 `git diff --check`、`git diff --cached --check`、`git status`、`git log -1 --oneline` 和 `git branch -a`。只暂存任务范围内的文件，并检查暂存清单、差异和最终提交内容。公开仓库严禁提交 Wi-Fi 密码、设备密码、Token、私钥或真实个人网络配置。

## 项目卫生

- 优先维护和整合现有正式文档。每份文档只承担独立、长期的职责，规则、参数和项目状态在对应来源维护，其他文档通过链接引用。实现或配置改变后同步更新。及时整合或删除已经过时、重复和被替代的文档，历史由 Git 追溯。新文档须有独立的长期用途，避免副本、备份及版本后缀。阶段开发报告、验收结果及修复记录直接在 Codex 对话交付。
- 日常构建统一使用默认 `.pio/`，普通阶段开发无需独立输出目录和交付包。用后及时清理本阶段产生的一次性脚本、日志、测试文件，只有持续复用的工具进入 `tools/`。Git 仅跟踪所需源码和正式资料，排除缓存、固件二进制、日志和运行数据。正式安装包、校验清单及发布说明由 GitHub Releases 管理，对应的固件归档在本地保留。保留用户原有资料及权属未确认的文件。
- 正式替代旧实现时删除失去用途的旧代码及兼容路径，及时移除未使用的依赖、导入、变量、函数和模块。按当前需求引入模块、抽象与依赖，保持合理分层。当前阶段引入的卫生问题在当前阶段解决。
- 测试围绕业务规则、安全和实际使用闭环，规则变化时同步维护。清除重复、针对废弃实现或已无验证价值的测试和诊断程序，保留真实回归覆盖。测试数量及覆盖率不能替代验证价值。

阶段提交前核对文档与实现是否一致、事实来源是否唯一、文档是否有效、代码和兼容路径是否仍在使用、抽象和依赖是否必要、测试是否对应当前规则、临时文件是否清理、构建产物位置是否正确、Git 清单及目录结构是否克制，以及是否越过阶段范围。阶段报告在对话中简述 Project Hygiene 检查结果。
