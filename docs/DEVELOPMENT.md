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

设备 Web 依赖 ADR-004 指定的 ArduinoJson 7，项目固定 `7.4.3`。若两个固件目标的 `.pio/libdeps/<环境>/ArduinoJson/src/ArduinoJson.h` 缺失，由负责人在项目根目录手动安装。[ArduinoJson 7 安装说明](https://arduinojson.org/v7/how-to/install-arduinojson/) · [版本记录](https://arduinojson.org/v7/revisions/)

```powershell
$plantHubPio = Join-Path $env:PLATFORMIO_CORE_DIR 'penv\Scripts\pio.exe'
& $plantHubPio pkg install -e planthub_rev_b -e planthub_rev_b_commission -l 'bblanchon/ArduinoJson@7.4.3' --no-save
```

## 构建与验证

```powershell
$plantHubPio = Join-Path $env:PLATFORMIO_CORE_DIR 'penv\Scripts\pio.exe'
& $plantHubPio run -e planthub_rev_b
& $plantHubPio test -e native
```

- `planthub_rev_b` 链接完整设备入口及 Core、Application、传感器、FreeRTOS 泵控、NVS、LittleFS、时钟、Wi-Fi 与设备 Web。构建工具提供完整入口的 Flash 和静态 RAM 数据，动态内存、栈余量和 PSRAM 使用以实物测量为准。原最小入口数据仅为历史基线。
- `native` 编译正式 `src/core/`、`src/application/`、可移植存储和网络时钟逻辑，运行 `test/native/` 下的 Unity 测试。`test_application/` 以模拟时钟、设备和存储验证两盆植物闭环及安全门控。`test_storage/` 注入持久化各阶段的结果，验证正式恢复决策。`test_network/` 验证连接退避、UTC 信任、历史确认和离线灌溉门控。真实 Wi-Fi、SNTP、NVS、LittleFS 和 FreeRTOS 的运行行为仍需上板验证。
- 两个环境都通过编译期断言核验 C++17。固件使用 `-std=gnu++17`，以支持 ESP-IDF 头文件的 `typeof` 和 FreeRTOS 的可变参数宏扩展。Native 使用 `-std=c++17` 验证可移植源码。固件构建须检查 APP 限额、Flash/RAM 和警告，使用框架分区工具核对 [分区文件](../partitions.csv) 及生成的表。主机测试须检查编译器、测试计数及实际编译的源码。
- 工具链迁移验收先执行 `& $plantHubPio run -e planthub_rev_b -e native -t clean` 清理两项构建产物，再运行上面的构建和测试，核对实际编译命令。保留 `.pio/libdeps/` 中的项目库缓存。
- 硬件候选配置及实物验收范围见 [Rev B 硬件基线](../hardware/rev-b/README.md)。烧录和实物试验按其中的授权约束执行。

## 首次存储初始化与 H1 诊断

从长期工作区 E:\gitProject\PlantHub 操作，保持控制板仅 USB 供电，断开泵动力和外接负载。以下构建和上传使用 `--disable-auto-clean` 保留共享构建目录中的现有模拟器产物。Arduino UART0 和 ESP32-S3 原生 USB Serial/JTAG 均以 115200 输出一次启动摘要。日常构建只输出摘要，`planthub_rev_b_commission` 才接受本地串口指令。

```powershell
Set-Location 'E:\gitProject\PlantHub'
git status -sb
git rev-parse HEAD
$env:PLATFORMIO_CORE_DIR = 'D:\DevTools\PlatformIO'
$pio = Join-Path $env:PLATFORMIO_CORE_DIR 'penv\Scripts\pio.exe'
& $pio --version
& $pio run --disable-auto-clean -e planthub_rev_b_commission
if ($LASTEXITCODE -ne 0) { throw 'H1 build failed' }
& $pio run --disable-auto-clean -e planthub_rev_b_commission -t upload --upload-port COM6
if ($LASTEXITCODE -ne 0) { throw 'H1 upload failed' }
& $pio device monitor --port COM6 --baud 115200 --eol LF
```

连接监视器后发送 `STATUS`，按需发送下列指令。每条指令单独按回车，不启用本地回显。通过 Ctrl+] 退出监视器。

| 指令 | 预期与条件 |
| --- | --- |
| `STATUS` | 检查 Flash 物理容量、PSRAM 容量和初始化、配置与账本状态、NVS 授权、LittleFS 状态与可用字节、STA/AP、UTC 信任、I²C 和泵禁用。N16R8 板型预期 Flash 16777216 B、PSRAM 8388608 B。无已保存网络时 STA 未配置且 UTC 未同步。 |
| `PSRAM TEST` | `OK PSRAM TEST bytes=65536 patterns=2`。专用堆分配失败或校验不一致时保留输出。 |
| `I2C SCAN`、`SENSORS READ` | 空板预期无设备应答，采集报告缺失或通信异常。接线后检查 ADS1115 0x48、两路原始码与 ±4.096 V 档的估算电压，以及 SHT31 候选 0x44、温湿度和两个 CRC。 |
| `AP START <password>`、`AP STOP` | 在受控环境输入自行设置的 8～63 个可打印 ASCII 字符组成的 WPA2 密码。固件不回显密码，不保存 STA 凭据。输出 `OK AP STARTED ssid=PlantHub-H1-…` 后用本地客户端加入，发送 `STATUS` 查看 AP IPv4，按需从客户端 ping 该地址。用 `AP STOP` 提前结束，授权窗口上限十分钟。 |
| `PROVISION NEW STORAGE` | 负责人独立确认设备从未投入使用，泵动力已断开，且状态显示泵输出停用、NVS 未授权。预期 `OK NVS AUTHORIZED; REBOOT TO INITIALIZE`。按 EN 后重新查询，账本授权应从 `initializing` 变为 `initialized`，应用进入 `ready`。拒绝时先查 `STATUS`。已授权时重启续办，已有或异常数据保留。 |
| `FORMAT NEW LITTLEFS` | 仅在负责人独立确认历史分区从未使用或正在接续本次首次格式化时输入。预期 `OK LITTLEFS READY`，随后 `STATUS` 显示 `fs_auth=complete`、挂载 `ESP_OK` 与可用字节。命令独立于 NVS 首次授权，只处理正式 `spiffs` 历史分区。 |

LittleFS 首次操作必须逐段确认历史分区完全为擦除态，再把 `pending` 授权可靠写入 NVS。挂载失败本身不构成格式化依据。非空但未挂载、授权记录不可读、已有可挂载数据或已完成的分区均受保护。遇到 `fs_auth=pending` 时保留电源和输出记录，确认是同一次授权操作后，可在专用固件重新输入格式化命令。已可挂载时只补记完成，原进程若报告授权读写失败则先按 EN 重启复查。正常固件对待接续或不可确认授权的历史分区保持禁写。完成前使用本版本的专用固件，避免旧版本绕开授权日志。

USB 供电可完成上面的状态、PSRAM、存储、空总线和临时 AP 检查。实际传感器及泵控步骤见[Rev B 实物核验](../hardware/rev-b/README.md#h1-实物核验)。完成后退出串口监视器，恢复正常固件并保留初始化数据。

```powershell
& $pio run --disable-auto-clean -e planthub_rev_b
if ($LASTEXITCODE -ne 0) { throw 'Normal build failed' }
& $pio run --disable-auto-clean -e planthub_rev_b -t upload --upload-port COM6
if ($LASTEXITCODE -ne 0) { throw 'Normal upload failed' }
& $pio device monitor --port COM6 --baud 115200 --eol LF
```

上述上传使用原分区表及应用镜像，NVS 和 LittleFS 数据分区保留。初始化与恢复过程禁止使用 `erase` 或 `uploadfs`。

## 首次设备 Web 试用

以下步骤用于已完成 H1 的 Rev B。经负责人授权烧录后，保持仅 USB 供电并断开泵动力。先确认 H1 的存储与实际启动分区。全新板按[首次存储初始化与 H1 诊断](#首次存储初始化与-h1-诊断)准备。已有设备升级保留原分区布局、NVS 和 LittleFS，挂载异常按原恢复流程核查。

1. 核对串口设备和启动日志。下面的 `0x10000` 只适用于确认当前从原 Rev B `app0` 启动的设备。`app0` 与 `app1` 各为 4 MiB，其他启动槽或布局应先核对实际地址和镜像适用性。以下命令只写已核对的应用槽。

   ```powershell
   $plantHubPio = Join-Path $env:PLATFORMIO_CORE_DIR 'penv\Scripts\pio.exe'
   $plantHubPython = Join-Path $env:PLATFORMIO_CORE_DIR 'penv\Scripts\python.exe'
   $plantHubPort = Read-Host '输入已核对的 ESP32 串口'
   & $plantHubPio run --disable-auto-clean -e planthub_rev_b_commission -e planthub_rev_b
   if ($LASTEXITCODE -ne 0) { throw 'Rev B build failed' }
   & $plantHubPython -m esptool --chip esp32s3 --port $plantHubPort write-flash 0x10000 .pio/build/planthub_rev_b_commission/firmware.bin
   if ($LASTEXITCODE -ne 0) { throw 'Application update failed' }
   & $plantHubPio device monitor --port $plantHubPort --baud 115200 --eol LF
   ```

2. 用 `STATUS` 确认应用 `ready`、泵输出禁用。在无回显的 USB 串口发送 `WEB ADMIN <自选的管理员密码>`。密码要求 12～64 个非空格的可打印 ASCII 字符。成功后管理员账户为 `admin`，已有管理员的设备直接沿用原密码。若已有可用 STA 配置，直接用串口报告的设备地址访问。
3. 需要配网时，发送 `AP START <自选的 WPA2 密码>`，从串口取得临时 AP 名称、地址和一次性配网码。手机或电脑加入此 AP，在浏览器打开该 AP 的 HTTP 地址，输入家庭 Wi-Fi 信息和配网码。页面显示请求受理后继续看串口，确认 STA 获得 IP。获址后的临时 AP 按原规则关闭，也可在现场用 `AP STOP` 提前结束。
4. 让客户端加入同一受信任的家庭局域网，打开串口报告的 `http://<STA 地址>/`，在浏览器提示中输入 `admin` 和自选密码。核对诊断、传感器、配置、停止后的自动暂停状态和现有历史。新灌溉在真实输出禁用期间明确拒绝。记录实际 AP 关闭、重启重连和历史保留结果。HTTP Basic 用于现场可信局域网，避免访客网络和路由器端口转发。
5. 退出串口监视器。在同一已核对的应用槽以同样方式更新 `planthub_rev_b/firmware.bin` 并复查。日常固件使用已存网络和管理员凭据，需现场重开配网时再使用诊断构建。应用升级禁止使用全片擦除、存储初始化或 `uploadfs` 代替。

## Windows 模拟器

在项目根目录双击 `Start-PlantHub.bat`。脚本检查 PATH 上已有的 CMake（3.16 及以上）、支持 C++17 的 MinGW-w64 GCC 及 `mingw32-make.exe`，按需编译独立主机目标，服务就绪后打开默认浏览器。默认地址为 `http://127.0.0.1:8080/`。若缺工具，由项目负责人按[工具链](#工具链)准备现有 GCC，并从 [CMake 官网](https://cmake.org/download/)准备 CMake 后加入 PATH。模拟器运行只需要构建后的主机程序及仓库的 `frontend/` 资源。

- 双击 `Stop-PlantHub.bat` 正常退出。运行中关闭会先停虚拟泵并保存结算和自动暂停，再退出。普通空闲关闭保留已保存的自动状态。浏览器关闭后服务继续运行。
- 默认运行目录为 `data/simulation/`。首次运行在该目录尚不存在时初始化龟背竹与绿萝。两个分区的模拟校准流量均为 600 mL/min，单次限额 150 mL、每日限额 450 mL。分区自动模式默认关闭，模拟采集每 2 秒、首页每 5 秒刷新。可从 40 mL 的手动请求开始体验约 4 秒的运行过程。
- 业务配置、额度、自动暂停、请求凭据及 CSV 历史保存在运行目录。设置页的模拟输入仅在当前进程生效。模拟历史暂由试用者按需归档，服务保留已有文件。初始化过程中断可用 `Start-PlantHub.bat -Initialize` 续办。遇到已有运行数据缺失或损坏时先检查设置页诊断和原始文件。另开试用可用 `-DataDirectory` 指定独立目录。
- 端口占用时可用 `Start-PlantHub.bat -Port 8081`，停止时传入相同的 `-Port`。重复启动会提示已有实例。构建产物与启动日志位于 `.pio/build/simulator/`。

### 浏览器业务操作

1. 打开「植物」。可添加一盆暂未绑定探头或分区的植物。新增探头需要空闲逻辑通道，保存后可在植物编辑中绑定。启用、停用和删除按现有关系校验。若探头仍代表一个分区，先在「分区与规则」中清除或替换它。
2. 打开探头的「标定」。输入两点参考值，或模拟干湿状态后点击采集干点、湿点。采集等待更新且有效的原始读数。预览后保存并等待下次采样。
3. 在「灌溉 → 水泵管理」设置流量与运行时限。可先填量杯收集量和标定时长，点「计算流量」再保存。在「分区与规则」选择水泵、设置额度及自动模式，从植物页完成分区关联。
4. 在「手动灌溉」选择分区和剂量。服务确认后可查看倒计时、执行、结算及历史。在「灌溉分组」建立有序成员，填入每次执行的分区剂量再提交。全局停止会取消未执行成员，并保留自动暂停，恢复入口和故障解除各自独立。
5. 定时试用可设置接下来几分钟内的时刻与剂量，并核对「设置」中的允许时段。智能试用先选择已启用植物的代表探头，设置阈值、连续次数、剂量和冷却，再在设置中降低对应模拟通道湿度。模拟采集状态可切到缺测、失败或无效，只有有效低湿度样本能满足触发条件。
6. 可在设置中用 1、4 或 10 倍速度推进同一模拟时间轴。调度、采样、水泵期限和 UTC 同步推进。正常退出保存模拟 UTC，重启采用保存时间与 Windows 时间中较晚者，并恢复 1 倍速度。异常退出可能回到最近一次正常关机时间，原有日期、额度和请求保护仍生效。

以下命令可单独编译主机目标。

```powershell
cmake -S simulator -B .pio/build/simulator -G 'MinGW Makefiles' -DCMAKE_BUILD_TYPE=Release
cmake --build .pio/build/simulator --parallel 4
```

## Git 与版本

`main` 为长期主分支，按阶段开设短期英文分支。M2-A、M2-B 和 M2-C 共用 `feat/m2-device-platform`。阶段验收后，经项目负责人授权合并及清理分支。提交说明使用简体中文，阶段进度记入 [ROADMAP.md](ROADMAP.md)，版本变更记入 [CHANGELOG.md](../CHANGELOG.md)。硬件与软件各自管理版本，正式软件 Tag 使用语义化版本。普通阶段提交无需 Tag。禁止擅自改写历史、删除正式发布记录或清理用户未提交工作。

提交前运行 `git diff --check`、`git diff --cached --check`、`git status`、`git log -1 --oneline` 和 `git branch -a`。只暂存任务范围内的文件，并检查暂存清单、差异和最终提交内容。公开仓库严禁提交 Wi-Fi 密码、设备密码、Token、私钥或真实个人网络配置。

## 项目卫生

- 优先维护和整合现有正式文档。每份文档只承担独立、长期的职责，规则、参数和项目状态在对应来源维护，其他文档通过链接引用。实现或配置改变后同步更新。及时整合或删除已经过时、重复和被替代的文档，历史由 Git 追溯。新文档须有独立的长期用途，避免副本、备份及版本后缀。阶段开发报告、验收结果及修复记录直接在 Codex 对话交付。
- 日常构建统一使用默认 `.pio/`，普通阶段开发无需独立输出目录和交付包。用后及时清理本阶段产生的一次性脚本、日志、测试文件，只有持续复用的工具进入 `tools/`。Git 仅跟踪所需源码和正式资料，排除缓存、固件二进制、日志和运行数据。正式交付产物在正式发布时生成，历史产物原则上由 GitHub Releases 管理。保留用户原有资料及权属未确认的文件。
- 正式替代旧实现时删除失去用途的旧代码及兼容路径，及时移除未使用的依赖、导入、变量、函数和模块。按当前需求引入模块、抽象与依赖，保持合理分层。当前阶段引入的卫生问题在当前阶段解决。
- 测试围绕业务规则、安全和实际使用闭环，规则变化时同步维护。清除重复、针对废弃实现或已无验证价值的测试和诊断程序，保留真实回归覆盖。测试数量及覆盖率不能替代验证价值。

阶段提交前核对文档与实现是否一致、事实来源是否唯一、文档是否有效、代码和兼容路径是否仍在使用、抽象和依赖是否必要、测试是否对应当前规则、临时文件是否清理、构建产物位置是否正确、Git 清单及目录结构是否克制，以及是否越过阶段范围。阶段报告在对话中简述 Project Hygiene 检查结果。
