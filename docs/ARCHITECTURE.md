# 软件架构

PlantHub 在 ESP32 上运行轻量分层模块化单体。可信家庭局域网内的浏览器通过本地 HTTP API 操作设备。网络重连独立处理，必要功能在互联网中断时继续运行，时间失效处理见 [产品规范](PRODUCT_SPEC.md#时间与历史)。

## 分层与依赖

| 层 | 职责与依赖 |
| --- | --- |
| Core | 业务模型、参数校验、标定与换算、灌溉规则和状态机。仅依赖标准 C++ 与本层代码，可在 Windows、Linux、macOS 独立构建。禁止依赖 Arduino、硬件、实际时钟、存储、HTTP 和 JSON。 |
| Application | 组织监测、灌溉、调度、配置、历史和系统用例。依赖 Core 和自身接口。按实际替换或测试需求定义传感器、水泵、时钟、配置和历史接口。 |
| Platform | 实现 Application 所需的平台接口，负责板级配置、驱动、存储、Wi-Fi、时钟和诊断。依赖应用接口、所需 Core 类型与嵌入式框架。 |
| Web | 处理 HTTP 路由、参数解析、访问控制、JSON 及静态资源响应。依赖 Application 和必要的 Core 类型。禁止直接访问 GPIO 或绕过灌溉入口。 |
| Bootstrap | `main.cpp` 创建对象、注入依赖、初始化及启动服务。业务规则由相应分层管理。 |

依赖保持单向，普通计算、数据模型、校验和状态机直接使用函数、结构体或具体类。前端位于 `frontend/`，业务访问统一走 HTTP API。M0-B 创建实际使用的入口、板级配置与测试，其他模块随用例落地。

Core 以调用方提供的可用逻辑通道校验业务配置。Rev B 逻辑通道从 1 开始，按板级配置顺序映射到 ADC 输入和水泵引脚。配置校验返回业务错误及相关实体。灌溉模块在静态就绪检查之上验证请求来源及运行条件。业务关系和就绪条件见 [产品规范](PRODUCT_SPEC.md#模型与关系)。

## 灌溉执行

手动、定时和智能请求共用 Application 入口，依次检查条件、持久化预留额度及执行凭据、启动、停止和保存结果。Core 提供条件判断及状态转换。产品约束详见 [灌溉规则](PRODUCT_SPEC.md#灌溉规则)。

- `core/model` 保存静态配置和普通记录类型，`core/validation` 校验配置与静态就绪条件，`core/calibration` 换算时长、水量与结算额度。M1-B 的 `core/irrigation` 管理统一许可、全局执行资源、日期与自动触发，以及关键状态候选与恢复。
- 一个 Core 实例维护全局执行状态。受理后生成计划快照，可靠保存预留及执行 ID 后才发出一次启动许可。许可携带计划与最大绝对单调截止时间。执行中的快照固定流量、剂量和时限。设备确认关泵后生成结算候选，可靠结算后释放资源并可提取对应的历史记录。
- 全局自动灌溉时段属于 `SystemConfig`。Core 在触发、受理和启动前校验自动任务，并在时段关闭时撤销尚未确认启动的自动任务。已经确认运行的泵继续执行原有单调截止时间。分组仅在当前启动周期维护原额度日，日期推进时取消剩余成员。
- 关键状态包含额度日期及固定偏移、定时消费水位与当日定时保护、分区累计及通道绑定、唯一待结算计划、执行 ID 水位、有限手动请求凭据、自动暂停、故障锁定及发生过灌溉的分区和通道。单调时间基准、最新读数和低湿度累计、候选任务、分组游标及设备事件均在当前启动周期内维护。
- 冷却关键状态分别记录分区 ID 和逻辑泵通道，每类最多 16 个身份，每个身份只保留最近一次灌溉事实。正常预留时回收已从生效配置删除且 ID 不复用的分区记录，继续保留通道记录。启动前确保结算与异常恢复所需的槽位可用，分组预查累计所需槽位。无法保留新身份时返回容量不足。
- `IrrigationScheduler::tick()` 由调用方按约一秒推进，观察设备事件和时钟，再按采集、历史和灌溉各自的时限执行。每轮尝试至多一个自动候选或分组成员，依 Core 顺序处理。采集只将该轮的新样本或缺测交给智能规则，发出许可前重新观察时间，由 Core 复核最近有效证据与时限。
- `IrrigationService` 持有单个 Core 实例，受理手动和分组请求并驱动执行。全局停止先调用 `PumpController::priorityStop()`，再由 Core 取消任务并暂停自动。设备接口独立接收优先停止，撤销未消费的许可，按事件发生顺序反馈。可信确认关闭前仍可报告真实的迟到启动。Measured 用实际停止时刻，NeverStarted 和 Unknown 用可靠确认关闭的时刻。
- 计划完成依据许可的绝对单调截止和一致的实测启停证据。已确认在截止前启动、停止时已到计划截止的运行，即使毫秒时长因启动延迟或时间戳量化略短，也可正常结算。提前停止、缺少启动确认且时长不足、超限或时间证据矛盾仍按原保护处理。历史及额度使用确认的实际时长，截止不顺延。
- `MonitoringService` 采集已绑定逻辑通道的土壤探头及空气数据，使用 Core 换算并分别执行缓存和历史采样。每路原始单调采样时刻在一次启动内标识采样。设备可返回具备原始时刻的缺测、失败或无效采样。未返回新样本时保留原缓存和采样时刻，智能规则收到该轮缺测。缺少可信 UTC 的记录保留空日期。
- `ConfigurationService` 读取、验证和可靠应用整个业务快照。新实体使用对应类型水位后的连续 ID，已有实体保留 ID。替换和恢复均走同一入口，由现有水位计算候选水位，并由 Core 校验显式解除关系后的配置。执行、待结算或分组未完时拒绝修改。当日账本中已关联的分区及逻辑泵通道须保持原配对，变更额度仍使用现有账本。应用新配置后统一重置临时自动依据与监测缓存，保留账本、冷却、定时消费、请求凭据和暂停状态。

独立 FreeRTOS 泵控任务集中执行两路互斥、许可消费、关泵及反馈。普通服务通过单许可槽和有界反馈交换状态。优先停止与启动共用临界区，匹配运行许可时先关闭两路输出并取时，再标记停止，任务随后提交反馈。匹配排队许可时直接撤销启动；未匹配的命令不会切断正在执行的其他许可。泵控任务固定在 CPU1，启动前校验原始单调截止时限，截止后不得启动。具备已确认的输出极性时，启动前先配置 TG1/T1 单次截止中断，使用 IRAM 代码和寄存器直接关泵并记录真实时刻。任务也独立检查截止。中断与优先停止交错时保留首个有效关停时刻，异常时按未知或故障交由 Core 结算。停止调用已经受理时，任务调度和反馈可以稍后恢复。Flash 争用下的实际停泵时延由实物验收确认。

固定 ESP-IDF 的 panic 派发先停对端核心，再进入转储和重启处理。固件在停核后仅由该路径调用的 `esp_ipc_isr_stall_abort()` 入口通过 IRAM 包装和内部 DRAM 中的已确认极性直接关输出，操作不获取泵控锁，不尝试写账本，原 SDK 诊断及重启继续执行。常规 \`esp_restart()\` 通过 SDK 关闭回调封闭启动路径并关泵。绕过入口的复位和主控彻底失效需要独立的硬件保护，验收顺序见 [Rev B 硬件基线](../hardware/rev-b/README.md#验收边界)。

## Rev B 固件装配

- 统一固件使用两路高有效候选。泵控任务先禁用 GPIO，配置截止中断及重启回调，写入关闭电平后启用输出。任务创建或初始化失败时，应用显示泵控不可用并拒绝执行。应用等待执行层就绪且空闲，再恢复配置及账本。设备每次启动调用现有全局停止并可靠暂停自动，保留已配置的分区模式，需主动恢复才能再次自动灌溉。执行层状态只反映 GPIO 控制，实物验证见 [Rev B 验收边界](../hardware/rev-b/README.md#验收边界)。
- 单次触发前用设备时钟标记采样。ADS1115 按板级通道以单端 ±4.096 V、128 SPS 读取，核对转换完成和配置，区分超时、传输失败、无效值和真实零。SHT31 使用板级候选地址及单次命令，校验温度与湿度两个 CRC。采集和 I²C 等待只发生在普通服务。
- 启动挂载 LittleFS、启动已有 STA 配置，每轮推进 Wi-Fi 和时钟，约一秒推进应用及已加载配置的历史维护。可信 UTC 的确认事件先交给历史模块。网络和历史故障各自处理，应用仍使用自身时间和存储门控。
- 统一固件通过 UART0 及原生 USB 提供状态和本地维护。耗时诊断及存储操作要求执行层及应用空闲。NVS 仍调用原有 `provisionNewStorage()`，授权后重启恢复。LittleFS 使用独立授权，首次逐段核验擦除态并保存待接续记录后才允许格式化。完成记录可靠保存后开放挂载与写入。命令及失败处理见[开发指南](DEVELOPMENT.md#首次存储初始化与-h1-诊断)。

## 存储与发布

M2-A 通过 ESP-IDF NVS 保存配置与关键状态，以 LittleFS 保存监测及灌溉历史。实时采集和运行中的单调时间留在 RAM。网络凭据由 [Wi-Fi 驱动](#时钟与网络平台)单独维护。

- `ConfigStore` 保存完整配置及五类实体 ID 水位。Application 校验配置、水位及当前额度日的记账关系，配置可靠保存后才切换生效。
- `RuntimeStateStore` 保存 Core 关键状态和 Application 凭据时间元数据。调用方编码出有界的独立副本，后台 FreeRTOS 任务负责 NVS 事务。一个槽位保存原 `SaveId` 和完成结果，直到 `pollSave()` 取走。Application 在关泵确认后加载数据，由现有 Core 规则恢复并结算未完成的执行。保存失败继续执行启泵、恢复自动与解除故障的原有保护，Application 至少间隔一秒才能重试最新快照。
- `HistorySink` 按 `executionId` 接收每次可靠结算的记录，额度结算独立于普通历史。一次结算只尝试写入一次，失败在当前启动周期保留警告。关键结算已保存、普通历史尚未写入时断电，可能形成历史缺口。配置不可用时，Application 仍可采集空气数据。

### 快照格式与 NVS 提交

正式编码见 [SnapshotCodec](../src/platform/storage/SnapshotCodec.cpp)。配置和关键状态分别使用标识 `PHCF`、`PHRT`，存储格式版本均为 1。12 字节头依次是 4 字节标识、16 位版本、16 位保留字段和 32 位负载长度。尾部为 32 位 CRC-32/ISO-HDLC，覆盖头部和负载。整数使用定宽小端，带符号整数用二进制补码，浮点用 IEEE 754 binary32。布尔和 optional 存在标志各占 1 字节，枚举用该版本顺序对应的 1 字节值。名称带 8 位字节长度，集合带 16 位元素数。执行 ID、请求 ID、额度日和 UTC 秒保留 64 位。自动触发保留额度日和触发分钟，单调样本时间只在原启动周期使用。R08 分区和通道冷却事实各自保存，Core 在重启后分别重算等待时限。

配置整条记录上限 4096 字节，名称上限 255 字节。单区定时时刻受一天 1440 个唯一分钟限制，配置集合和分组成员受总负载限制。关键状态上限 2048 字节，使用 Core 的 16 分区、16 通道及 8 条凭据上限，每条分组凭据至多 16 个剂量。超限导致保存失败。读取先验证长度、类别、版本、CRC 和字段格式，再由 Application/Core 验证业务关系、硬件能力及账本有效性。配置 `schemaVersion` 独立于存储格式版本。

20 KiB `nvs` 分区使用 `planthub` 命名空间。配置使用 `config`、`config_next` 两个候选键，关键状态使用 `runtime`、`runtime_next`。每类原 `*_busy` 键保存 1 字节提交选择值，`0x10` 选原键，`0x11` 选 `*_next`。旧开发协议的 `0/1` 报告格式不兼容，保留原数据供独立处置。PHCF、PHRT 的负载和上限沿用版本 1。

保存先回收两类未选中的副本，再提交目标未选中键的完整候选，最后提交选择值。所有提交串行，正常状况下的峰值为两份已选中快照加一份候选和少量 NVS 条目。选择值提交成功后才向 Application 确认。候选写入中断时，重启仍只加载上一份选中快照。若它包含待结算预留，Core 按既有规则保守结算并锁定故障。恢复结算再次中断时仍从同一预留计算，选中已结算快照后不会再次结算。

SDK 的 `ESP_ERR_NVS_REMOVE_FAILED` 可能在重新初始化后完成写入。选择写入或提交结果不确定时，当次启动暂停提交，重启以 NVS 恢复后可验证的选择值及其完整快照为准。如果选择值或选中的数据缺失、损坏或无法验证，保持存储故障保护。未选中的快照即使 CRC 正确也不会被加载。[ESP-IDF NVS 参考](https://docs.espressif.com/projects/esp-idf/en/v5.5.2/esp32s3/api-reference/storage/nvs_flash.html)

Arduino-ESP32 3.3.6 启动遇到 NVS 无空页或新格式时会尝试擦除分区。Rev B 通过链接包装 `nvs_flash_init` 保留原始错误并阻止框架进入擦除分支。适配器报告不兼容或读取失败。更新只写 PlantHub 私有键。

关键状态随 Application 请求写入。每日额度推进、定时触发消费、启泵前预留、停泵后结算和凭据元数据变化都可能产生保存。到达凭据保留期时，当轮清理也会保存一次快照。启泵前与结算后的保存时点沿用原有规则。定时密集配置或时钟反复失去连续性可能增加消费水位保存，普通 tick 和实时读数留在 RAM。配置由提交变更或初始化触发保存，历史随现有采样周期写入 LittleFS。实物验收测量上述场景的写入频率、连续更新余量及 Flash 调度影响。

### 可信初始化

在确认设备从未投入使用、泵动力断开、执行层空闲、自动暂停且应用尚未启用配置和账本后，项目负责人可授权调用 `provisionNewStorage()`。入口确认两种选择值和四个数据键均缺失，再将关键状态选择值提交为 `0x12`。该值同时记录首次授权并表示确定的空 `initializing=true` 种子。若中断后未保留该值，空白存储仍报告缺失，需要负责人授权重试。整片擦除后的本机空白数据无法证明既往使用历史。

已选种子或选中的关键状态仍在初始化，且配置尚无选择值时，配置报告 `FirstUse`，允许重写曾中断的默认配置候选。默认配置被选中后，重启直接加载该配置，继续保存最终关键状态。若最终关键状态尚未选中，仍从已确认的初始化状态续办。选中最终状态后，配置或关键状态丢失、损坏、不兼容和读取失败均阻止正常灌溉。

### 历史文件

LittleFS 挂载 `spiffs` 分区。挂载失败时禁止自动格式化。新文件系统须经项目负责人授权另行建立。两类历史目录为 `/history/monitoring/` 和 `/history/irrigation/`，按记录自身 UTC 日期追加 `YYYY-MM-DD.csv`。监测区分土壤和空气行，保留原始单调采样时刻、可选 UTC 秒、土壤探头 ID、ADC 计数、土壤相对湿度百分比、读数状态、气温 °C、相对空气湿度百分比和 VPD kPa。灌溉保留执行、分区及水泵 ID、来源、目标 mL、标定流量 mL/min、实际 ms、估算 mL、可选开始 UTC 秒、结果和停止原因。空值用空字段，实际零值写成数字，非有限测量值表示为 `nan`、`inf`、`-inf`。CSV 表头见 [HistoryFormat](../src/platform/storage/HistoryFormat.cpp)。

缺少可信 UTC 的记录进入各自的 `untimed.csv`，监测和灌溉文件分别限 256 KiB 和 128 KiB，满后报告写入失败。追加保留约 20% 文件系统空间及本次写入余量。历史适配器的写入、维护和读取在同一普通服务上下文中顺序调用，可列出合法文件或逐文件分块读取。追加失败会尝试恢复原文件长度，后续追加核对表头和行尾。实际容量、掉电、部分写入以及 Flash 操作对独立泵控截止时间的影响由后续实物验收验证。

历史清理须先收到可信时间来源独立核实绝对 UTC 的事件。普通 `maintain()` 样本用于检查日期有效性、提供生效配置，并核对至少 60 秒的 UTC 与单调时间连续性。失去有效 UTC、单调回拨或发现 UTC 跳变会撤销删除资格。恢复需要新的可信确认和稳定观察，单靠跳变后的持续走时无法恢复。已有连续可信 UTC 水位继续限制回拨。若任一目录含晚于当前 UTC 日的文件，两类均暂停删除。只有超过保留期的完整日文件可删除，当天计入保留期。未定时和非法文件名不参与清理，空间不足只报告写入失败。

构建从 `frontend/` 的共享页面和配网资源生成 gzip 数组并链接进应用镜像。模拟设置模块由 Windows 服务单独提供。历史继续保存在现有 LittleFS 分区。Flash 布局见 [Rev B 硬件基线](../hardware/rev-b/README.md#flash-布局)。

## 时钟与网络平台

- [Esp32Clock](../src/platform/esp32/network/Esp32Clock.h) 实现现有 `Clock` 端口。单调时间取自 ESP Timer 的有符号 64 位启动后微秒，转换为向下取整的无符号 64 位毫秒。UTC 由已确认的 SNTP 样本和同次启动的单调时间推算。读时、状态、轮询及确认消费推进同一单调水位，事件自带的接收时刻只用于样本判断。回退立即撤销 UTC 和待消费确认，本启动周期内保持失效。Core 仍获得原始单调读数。
- 固定 SDK 的 SNTP 时间回调不提供回复来源和原请求字段。平台利用 lwIP TCP/IP 任务执行异步 IPv4 DNS 和单次 UDP 请求，解析 `pool.ntp.org` 后仅接受对应 IPv4、源端口 123、Originate Timestamp 匹配的回复。客户端发送字段用每请求唯一的 64 位值，首次校时无需本地 UTC。回复须为 48 字节 NTPv3/v4 服务器报文，已同步且层级为 1～15，包含有效的接收和发送时间。时间字段按网络字节序解析，跨 2036 年时代边界时按 2024-01-01 至 2100-01-01 前的范围展开。公共时间源依赖可信家庭网络和 DNS，请求归属校验不提供密码学认证。
- SNTP 请求窗口从排入 DNS 工作开始，回复必须在实际发送时刻及之后、请求开始加 20 秒之前到达 lwIP 接收回调。截止时刻相等视为超时。窗口内接收的回复可延迟消费，消费时样本仍须在 20 秒新鲜度内。最近尝试区分网络操作失败、超时、拒绝、取消和确认。迟到或无归属报文不能覆盖本轮结果，最近成功同步独立保留。取消先撤销请求归属，再尝试投递 PCB 清理。每个 PCB 建立前须成功安排独立于时钟对象的到期清理。ESP Timer 回调只非阻塞投递预分配消息，队列满约 100 毫秒后重试。TCP/IP 任务复核当前 PCB 的截止时间并负责释放。正常同步间隔一小时，失败或待复核时会话发起间隔至少 30 秒。断网或同步失败保留同次启动已确认的时间线。相差不超过一秒的回复可校准，小幅回拨时保持已发布时间。更大的正向或反向调整撤销 UTC，须两个独立有效请求的回复推进一致且相隔至少 15 秒才能重新确认。
- [Esp32Network](../src/platform/esp32/network/Esp32Network.h) 使用固定 SDK 的 STA 停止清理及再次启动事件隔离连接。默认处理器先释放 DHCP 和旧接口状态，新的 STA_START 才允许下一次连接。停启确认等待超过两秒时隔离旧事件，先确认射频已停止并清理旧 DHCP，再卸载 Wi-Fi 驱动并通过默认事件队列的 FIFO 确认旧事件已处理。随后重建接口和驱动，等待新的启动确认。失败恢复最多尝试三次，失败后至少间隔两秒。耗尽后保留故障，由可信调用方显式调用 `begin()` 重新启用恢复，服务轮询逐步推进。过程保留驱动凭据，不重启设备。依据见 [固定 SDK 的网络接口清理](https://github.com/espressif/esp-idf/blob/f56bea3d1f/components/esp_netif/lwip/esp_netif_lwip.c#L1245) 及 [Wi-Fi 停启接口](https://docs.espressif.com/projects/esp-idf/en/v5.5.2/esp32s3/api-reference/network/esp_wifi.html)。
- STA 的 20 秒连接期限按锁内一致的观察时刻与 DHCP 首次赋址时刻判断。截止相等视为超时，截止前赋址允许延迟轮询，排队的 GOT_IP 和延迟的 LOST_IP 不参与判断。上线及关闭 AP 前仍核对当前 STA 关联和实际 IPv4。失败后按 2 秒起始并逐步增加到 60 秒重试，连通后重置退避。保存失败停止尝试未确认的配置，已保存但射频启动失败单独报告。Wi-Fi 驱动独立保存 STA 凭据。
- 可信调用方先核实请求来源与授权，再从服务端配网授权上下文传入编号。每次新授权使用严格递增的非零编号，重试复用编号。窗口内同编号及参数开启保持幂等。AP 提交走 `configureStationFromProvisioning()`，在射频操作和保存前核验当前编号、状态及单调期限。通过接口及同源检查的 STA 请求使用 `configureStationFromLan()`，暂存后重新检查仍在 STA 且设备空闲。AP 凭据仅存 RAM。十分钟截止、新 STA 有效获址或主动撤销均终止配网资格并触发关闭。关闭可切回 STA 或停整个射频，STA 确认未完成时也允许后者。失败保留故障和可能仍开启的状态，自动关闭尝试最多三次，间隔至少两秒，随后可显式重试。关闭协议与物理射频停止时延分别验证。
- 装配时由同一普通服务上下文先推进 Wi-Fi 和 SNTP，使用 STA 的 IPv4 就绪状态作为发起 SNTP 的条件。收到 `Esp32Clock::takeUtcConfirmation()` 的一次性新事件时，先把它传给 `LittleFsHistory::confirmCleanupUtc()`，再用普通 `now()` 样本推进历史维护。确认事件带有从已确认时间线推算的当前 UTC 和对应单调时刻。网络状态和普通采样不会生成确认事件。网络不可用、SNTP 无应答、UTC 失效、存储故障及灌溉锁定分别处理，日界与额度保护沿用 Core。

## REST API 规划

接口使用 `/api/v1/`，API 版本独立于固件版本。HTTP 和 JSON 转换由 Web 层处理。业务及访问约束见[产品规范](PRODUCT_SPEC.md)。下表包含 M3 的整体接口规划，已实现的范围见[共享业务契约](#共享业务契约)。

| 方法 | 路径（相对 `/api/v1`） | 用途 |
| --- | --- | --- |
| GET | `/status` | 设备状态 |
| GET | `/monitoring/latest` | 最新环境及土壤监测 |
| GET、POST | `/plants` | 列表、新增 |
| PUT、DELETE | `/plants/{id}` | 编辑、删除 |
| GET、PUT | `/sensors/{id}` | 查询探头与修改标定配置 |
| GET、PUT | `/pumps/{id}` | 查询水泵与修改标定配置 |
| GET、POST | `/zones` | 列表、新增分区 |
| GET、POST | `/groups` | 列表、新增分组 |
| GET、PUT | `/zones/{id}/rule` | 查询、更新分区规则 |
| POST | `/irrigation/requests` | 受理灌溉请求 |
| POST | `/irrigation/stop` | 优先停止灌溉 |
| GET | `/irrigation/status` | 查询执行状态 |
| GET | `/history/readings` | 查询监测历史 |
| GET | `/history/irrigation` | 查询灌溉记录 |
| GET | `/history/export` | 导出 CSV |
| GET、PUT | `/settings` | 查询、更新配置 |
| GET | `/diagnostics` | 设备诊断 |

- 实现时统一 JSON 字段风格、稳定实体 ID、单位、机器可读错误码和 HTTP 状态码。限制请求体、历史查询范围和分页，按[存储约定](#存储与发布)验证并保存配置。
- 手动及分组请求使用唯一请求 ID，HTTP `202` 表示已受理。重试须复用原 ID 和原剂量内容，分组使用首次提交的分组 ID 和有序剂量列表。相同内容返回原请求状态或结果，内容冲突拒绝。自动重试限于[请求凭据保留期](PRODUCT_SPEC.md#灌溉规则)，期限外应由用户确认后创建新请求。
- 配置和控制接口遵循[访问规范](PRODUCT_SPEC.md#访问与首版范围)。业务 API 禁止返回真实 Wi-Fi 密码，并仅开放用户业务配置。物理引脚和设备地址由 `BoardProfile` 管理。

### 共享业务契约

`src/web/` 共用业务路由、数据字段和错误码。Windows 使用 Winsock 回环 HTTP、模拟采集和虚拟泵。UTC 取 Windows 时间与已保存模拟 UTC 中较晚者，后续与单调时间一起随 `steady_clock` 推进。调整倍速保留原时刻，正常退出保存 `clock.utc`。核心快照沿用 PHCF、PHRT 和原有业务模型，使用独占运行目录、同目录临时文件、刷新和原子替换。首次初始化先写入授权种子，再提供两盆示例配置，Application 完成初始化及日期记账。设备端从 ESP32 适配器获得真实时钟、采样及 LittleFS 历史。

| 方法及路径 | 主要响应和操作 |
| --- | --- |
| GET `/status` | `mode`、`bootStatus`、`utcSeconds`、`todayUsedMl`、`automaticConfigured`、`dashboardRefreshMs`。`todayUsedMl` 为当前额度日可靠持久化的已用额度，账本不可用时为 `null`。还返回时区、距午夜秒数、模拟时速及启停脚本使用的进程编号。 |
| GET `/monitoring/latest` | `soil` 为土壤读数数组，`air` 为空或空气读数。字段包含采样 UTC 秒、`status`、土壤 `rawAdcCounts` 和 `relativeMoisturePercent`，或空气 `temperatureC`、`humidityPercent` 和 `vpdKPa`。 |
| GET、POST `/plants`、`/sensors`、`/pumps`、`/zones`、`/groups` | 查询或新增配置项。新增返回 201 及分配后的稳定 `id`。配置项路径追加 `/{id}` 后可用 GET、PUT、DELETE 查询、更新或删除。分区读模型另列 `usedMl`、`reservedMl`、`remainingMl`。 |
| GET、PUT `/zones/{id}/rule` | 查询及更新分区规则。分区写入包含 `name`、`pumpId`、可空的 `representativeSensorId` 和 `rule`。规则含模式、两类上限、`schedule`、`lowMoisturePercent`、`consecutiveLowReadings`、`smartDoseMl`、`cooldownMs`。定时项为 `minuteOfDay` 和 `targetVolumeMl`。 |
| GET `/capabilities`、`/sensors/{id}/sample` | 读取逻辑通道列表和探头最新原始读数。标定采集要求 `captureEligible` 且 `sampledAtMs` 晚于本次采集开始时的读数。 |
| POST `/sensors/calibration`、`/pumps/calibration` | 探头用 `dryRaw`、`wetRaw`、`rawAdcCounts` 预览换算。水泵用 `collectedVolumeMl`、`durationMs` 计算流量。计算无副作用，配置仍通过实体接口保存。 |
| POST `/irrigation/preview`、`/irrigation/requests` | 单区参数为 `zoneId`、`targetVolumeMl`。组参数为 `groupId`、按成员顺序的 `orderedDosesMl`。预览返回总剂量和计算时长。执行还需 `requestId` 并经过完整规则。新受理返回 202，相同重试返回 200，编号冲突返回 409。 |
| GET `/irrigation/requests?requestId=…` | 查询同一凭据，`stage` 为 `accepted`、`in_progress` 或 `ended`。可靠结算后才返回最终 `result`。找不到凭据时返回 404。 |
| GET `/irrigation/status` | 当前 `phase`、活动计划及来源、可用的剩余时长和运行中估算量、`outputAvailable`、`automaticPaused`、`fault`、停泵确认、保存状态及活动分组的成员游标。 |
| POST `/irrigation/stop`、`/irrigation/resume`、`/irrigation/unlock` | 请求优先停止并暂停自动、恢复自动、或解除故障锁定。请求体为 `{}`。202 后读取执行状态确认结果。 |
| GET `/history/irrigation` | `records` 按执行 ID 倒序，每页最多 50 条，使用 `nextBeforeExecutionId` 作为 `beforeExecutionId` 查询参数。首页可发出 `latestPerZone=1` 请求，取得每个分区的最新记录。 |
| GET、PUT `/settings` | 读取或更新 `sampleIntervalMs`、`dashboardRefreshMs`、`historySampleIntervalMs`、`utcOffsetMinutes`、`autoWindowEnabled`、`autoStartMinute`、`autoEndMinute`，结束支持 1440。 |
| GET `/diagnostics` | 配置和关键状态加载结果，以及关键保存和两种历史写入错误。 |
| GET、PUT `/simulation/sensors` | 仅 Windows 模拟端。输入 `soil1Percent`、`soil2Percent`、`temperatureTenths`、`humidityTenths` 和三路状态 `soil1Status`、`soil2Status`、`airStatus`，状态支持 `success`、`missing`、`failed`、`invalid`。温度与空气湿度输入分别以 0.1 °C 和 0.1% RH 为单位。 |
| PUT `/simulation/clock` | 仅 Windows 模拟端。以 `rate` 选择 1、4 或 10 倍速度。 |
| POST `/simulation/shutdown` | 仅 Windows 模拟端。以 `{}` 请求正常进程退出。 |

字段使用 camelCase，枚举与 `error.code` 使用 snake_case。请求和执行 ID 使用十进制字符串，实体 ID 使用数值。未记录的时间或未知估算量保留 `null`，真实零值为 `0`。参数或业务限额不符返回 422，资源忙及故障冲突返回 409，时间、账本或存储不可用返回 503。写接口要求 JSON，单请求体限 4 KiB。Windows 只接受对应回环 Host 及同源 Origin，供本机试用。

### 设备端访问约定

- PlatformIO 从同一 `frontend/` 生成可复现的 gzip 静态资源，随应用镜像写入 Flash。设备按类型提供本机资源，使用 `Cache-Control: no-store` 及时加载新固件的页面。模拟输入模块仅由 Windows 服务提供。Arduino WebServer 提供监听和响应头，设备适配在接收层限制请求行、首部、请求体及收发时长，逐段以非阻塞方式处理单个连接。持久化和有界历史读取由应用循环负责，停泵与最大时限由独立控制路径和定时机制维持。
- 临时 AP 按实际本地地址仅开放配网页、配网资源及网络状态，允许 `POST /api/v1/network/provision` 提交 `ssid`、`password`、`code`。本地串口开启限时 WPA2 AP 并暂停自动，随机码绑定本次窗口。扫描只在有效窗口开放，`POST /api/v1/network/scan` 申请异步扫描，`GET` 读取状态和最多 24 条候选中的去重结果。扫描完成事件由网络服务消费，连接已在进行时先推进现有连接，运行中的扫描有独立截止。应用配置前重新检查授权与空闲状态。安装与操作见[首次设备 Web 试用](DEVELOPMENT.md#首次设备-web-试用)。
- STA 页面、监控、配置、历史和灌溉向可信家庭局域网免登录开放。设备逐次核对本地接口和 Host，写请求须携带精确同源 Origin。网络状态 `GET /api/v1/network/status` 返回 `stationState`、可空 `stationIp`、`stationIssue`、`stationConfigured` 及可能存在的 `lastSaveResult`。STA 页面可 `PUT /api/v1/network/station` 提交 `ssid` 和 `password`。两条配置写请求以 202 表示待处理，连接及保存结果以实际网络状态为准。升级忽略历史认证 NVS 数据，沿用已有 Wi-Fi、业务配置、账本及历史格式。
- 设备主状态报告 `networkState`、`stationIp`、`networkIssue` 及泵控初始化失败 `pump_unavailable`。新灌溉在运行服务未就绪时返回 503，停止仍可提交。`pumpsVerifiedOff` 是控制器软件状态，实物关停另行观察。缺测保持缺失或失败，未标定但有效的原始读数可用于采集干湿点。历史查询最多扫描 128 个目录项，读取最多 8 个文件各自末尾的 8 KiB，超出时以 `limited` 提示。

## 已确认的架构决策

| 编号 | 决策 | 原因及约束 |
| --- | --- | --- |
| ADR-001 | ESP32 独立运行、本地优先、模块化单体 | 减少家庭部署依赖，断网时保留必要的设备功能。 |
| ADR-002 | PlatformIO、pioarduino、Arduino-ESP32 3.3.x 与 C++17 | 兼顾开发效率、S3 支持和复现性，使用固定构建版本。 |
| ADR-003 | 原生 HTML/CSS/JS、ES Modules 和本地图表库 | 减少设备资源及部署依赖。Chart.js 4.x 随对应功能引入。 |
| ADR-004 | Arduino WebServer 与 REST API | 浏览器直连设备，JSON 转换留在 Web 层，使用 ArduinoJson 7.x。 |
| ADR-005 | Core、Application、Platform、Web 四层 | 将业务、设备适配和传输职责分开，入口负责组装。 |
| ADR-006 | Core 使用标准 C++，支持 Native 测试 | 在没有开发板和 Arduino 运行时的环境验证核心规则。 |
| ADR-007 | 按需抽象硬件、时钟和存储 | 接口服务实际替换和测试需求。 |
| ADR-008 | 引入 `IrrigationZone` | 分区作为最小灌水执行单元，支持共享水泵和分组。 |
| ADR-009 | 构建板卡、物理硬件及用户配置独立 | 业务配置变更不得重定义电气连接。 |
| ADR-010 | 保持轻量工程 | 家庭设备采用直接的函数、类和必要接口，规避微服务、ORM、完整 DDD、通用 Repository 和 CRUD 框架、依赖注入容器、事件总线及复杂插件体系。 |
| ADR-011 | 三种灌溉模式统一入口 | 三种请求共同受安全约束及执行记录管理。 |
| ADR-012 | 独立水泵控制任务 | 避免普通服务的阻塞影响启停时限。 |
| ADR-013 | 低湿度触发、固定剂量、冷却后判断 | 为水分渗透保留时间，控制单轮灌水量。 |
| ADR-014 | 限制单次和每日额度，持久化凭据 | 在重启、回拨及执行量不确定时保守记账。 |
| ADR-015 | 上电停泵、互斥、人工停止及重启不续灌 | 默认保守运行，实物上电、复位及掉电的行为须验收。 |
| ADR-016 | 单调时间与日期时间独立 | 避免校时跳变影响运行时限。 |
| ADR-017 | NVS 保存配置和关键状态 | 正常灌溉以关键状态可靠持久化为前提。 |
| ADR-018 | LittleFS 保存历史、网页资源内嵌 | 网页更新与历史数据隔离。 |
| ADR-019 | 16 MiB Flash 预留双约 4 MiB APP 分区 | 为后续 OTA 留出空间，容量及类型由实物确认。 |
| ADR-020 | 默认全天每 5 分钟采集、每 5 分钟存储及保留 14 天监测历史 | M1-B 独立审查后批准调整默认采集周期。采集周期继续可配，默认值见[产品规范](PRODUCT_SPEC.md#时间与历史)。 |
| ADR-021 | 按日追加 CSV、配置含 schema 版本 | 支持历史清理、导出与配置兼容性判断。 |
| ADR-022 | 首版五页、两盆植物使用闭环 | 先验证标定、监测、灌溉和回看，容量按现有通道限制。 |
| ADR-023 | 可信家庭局域网免登录访问 | 按接口分流，核对 Host 和写入 Origin，局域网 HTTP 端口禁止映射公网。 |
| ADR-024 | 远程、AI、OTA 和未安装传感器功能延期 | 功能随真实需求与硬件验证逐步引入。 |
| ADR-025 | 单仓库、短期分支、语义化版本和 AGENTS.md | Git 维护可追溯的阶段变更。 |
| ADR-026 | 执行 [M0～M7 路线](ROADMAP.md) | 按阶段验证工程、业务和实物。 |
| ADR-027 | `v0.1.0` 为有人值守原型 | 长期无人值守需要单独的硬件防护和稳定性验收。 |
