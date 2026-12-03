[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$SourceFile,
    [Parameter(Mandatory)][ValidateRange(1, 99)][int]$DeviceNumber,
    [Parameter(Mandatory)][ValidatePattern('^v?[0-9]+\.[0-9]+\.[0-9]+(-[A-Za-z0-9]+([.-][A-Za-z0-9]+)*)?$')][string]$Version,
    [Parameter(Mandatory)][ValidateSet('full-flash', 'app0', 'app1', 'coredump')][string]$BackupType,
    [ValidateSet('app0', 'app1', 'unknown')][string]$RunningPartition = 'unknown',
    [ValidatePattern('^([a-fA-F0-9]{40}|[a-fA-F0-9]{64})$')][string]$SourceCommit,
    [ValidatePattern('^[a-fA-F0-9]{64}$')][string]$ExpectedSha256,
    [ValidatePattern('^[\p{L}\p{N}][\p{L}\p{N}_ -]{0,63}$')][string]$FaultName,
    [datetime]$BackupDate = (Get-Date),
    [string]$ArchiveRoot,
    [ValidatePattern('^([a-fA-F0-9]{2}:){5}[a-fA-F0-9]{2}$')][string]$DeviceMac,
    [ValidatePattern('^[^\r\n]+$')][string]$ChipDescription,
    [ValidatePattern('^COM[1-9][0-9]*$')][string]$SerialPort,
    [ValidateRange(115200, 921600)][int]$BaudRate,
    [switch]$FlashVerified,
    [switch]$Json
)

$ErrorActionPreference = 'Stop'
if ($Json) { [Console]::OutputEncoding = [Text.UTF8Encoding]::new($false) }
function Get-BackupSha256([string]$Path) {
    $algorithm = [Security.Cryptography.SHA256]::Create()
    try {
        $stream = [IO.File]::OpenRead($Path)
        try { [BitConverter]::ToString($algorithm.ComputeHash($stream)).Replace('-', '').ToLowerInvariant() }
        finally { $stream.Dispose() }
    } finally { $algorithm.Dispose() }
}

$source = Get-Item -LiteralPath $SourceFile
if ($source -isnot [IO.FileInfo]) { throw '备份源必须是文件。' }
$defaultRoot = Join-Path (Split-Path -Parent $PSScriptRoot) 'backups'
if (!$ArchiveRoot) { $ArchiveRoot = $defaultRoot }
$root = [IO.Path]::GetFullPath($ArchiveRoot)
foreach ($protectedRoot in @($root, $defaultRoot)) {
    if ($source.FullName.StartsWith($protectedRoot.TrimEnd('\', '/') + [IO.Path]::DirectorySeparatorChar,
            [StringComparison]::OrdinalIgnoreCase)) {
        throw '请选择尚未归档的源文件。'
    }
}

$bytes, $name = switch ($BackupType) {
    'full-flash' { 0x1000000; '完整Flash备份.bin' }
    'app0' { 0x400000; 'APP0分区备份.bin' }
    'app1' { 0x400000; 'APP1分区备份.bin' }
    'coredump' { 0x10000; '故障转储.bin' }
}
if ($source.Length -ne $bytes) { throw "备份长度应为 $bytes B，实际为 $($source.Length) B。" }
$expected = Get-BackupSha256 $source.FullName
if ($ExpectedSha256 -and $expected -ine $ExpectedSha256) { throw '源文件与提供的 SHA-256 不符。' }

$device = '{0:D2}号主控' -f $DeviceNumber
$versionName = 'v' + $Version.TrimStart('v')
$date = $BackupDate.ToString('yyyyMMdd', [Globalization.CultureInfo]::InvariantCulture)
if ($BackupType -eq 'coredump') {
    if (!$FaultName -or $FaultName.EndsWith(' ')) { throw '故障转储需要提供简明故障名称。' }
    $parent = Join-Path $root '故障诊断'
    $folder = "$date-$FaultName"
} else {
    $parent = Join-Path (Join-Path $root '设备备份') $device
    $folder = "$versionName-$date"
}

[void][IO.Directory]::CreateDirectory($parent)
$partial = Join-Path $parent ('.备份-' + [guid]::NewGuid().ToString('N') + '.partial')
[void][IO.Directory]::CreateDirectory($partial)
try {
    $pending = Join-Path $partial $name
    [IO.File]::Copy($source.FullName, $pending)
    foreach ($file in @($pending, $source.FullName)) {
        if ((Get-Item -LiteralPath $file).Length -ne $bytes -or
            (Get-BackupSha256 $file) -ne $expected) {
            throw '备份长度或摘要不一致。'
        }
    }
    $running = if ($RunningPartition -eq 'unknown') { '未知' } else { $RunningPartition }
    $commit = if ($SourceCommit) { $SourceCommit } else { '未知' }
    $mac = if ($DeviceMac) { $DeviceMac } else { '未知' }
    $chip = if ($ChipDescription) { $ChipDescription } else { '未知' }
    $port = if ($SerialPort) { $SerialPort } else { '未知' }
    $baud = if ($BaudRate) { $BaudRate } else { '未知' }
    $readCheck = if ($FlashVerified -and $ExpectedSha256) { '完整读取及设备 Flash 独立摘要校验通过。' } else { '设备 Flash 读取校验记录未提供。' }
    $purpose = switch ($BackupType) {
        'full-flash' {
@'
这是整台主控的完整 Flash 系统镜像，用于严重故障或维护后恢复备份时的设备状态。
它包含系统程序、启动信息、Wi-Fi 配置、植物、分区、探头和水泵标定、灌溉规则、额度账本及已写入设备的历史。
整片恢复会覆盖设备当前内容，备份之后的数据可能丢失。恢复后先核对实物灌溉量、当天额度和安全状态，确认后再恢复自动灌溉。
镜像含个人数据，请私下保管，禁止公开发布。
'@
        }
        { $_ -in 'app0', 'app1' } {
            '这是单个应用运行分区的镜像，可用于识别当时的固件，或在核实目标分区后用于应用层救援。它不包含完整启动信息、独立配置区或历史区。'
        }
        'coredump' {
            '这是故障转储分区的原始数据，供定位异常。需要匹配的固件 ELF 才能可靠解析。转储可能含内存中的个人信息，请私下保管。'
        }
    }
    [IO.File]::WriteAllText((Join-Path $partial 'SHA256SUMS.txt'), "$expected  $name`n")
    [IO.File]::WriteAllText((Join-Path $partial '备份说明.txt'), @"
PlantHub 备份说明

$purpose

$readCheck
本地归档副本长度和 SHA-256 已复核。未测试实际恢复。

软件版本 $($versionName.Substring(1))
设备 $device
备份日期 $($BackupDate.ToString('yyyy-MM-dd', [Globalization.CultureInfo]::InvariantCulture))
备份类型 $BackupType
运行分区 $running
源码提交 $commit
芯片 $chip
MAC $mac
串口 $port
读取波特率 $baud
文件 $name
大小 $bytes B
SHA-256 $expected
"@, [Text.UTF8Encoding]::new($true))

    for ($index = 1; ; ++$index) {
        $leaf = if ($index -eq 1) { $folder } else { '{0}-{1:D2}' -f $folder, $index }
        $destination = Join-Path $parent $leaf
        if (Test-Path -LiteralPath $destination) { continue }
        try {
            [IO.Directory]::Move($partial, $destination)
            break
        } catch [IO.IOException] {
            if (!(Test-Path -LiteralPath $destination)) { throw }
        }
    }
    $result = [pscustomobject]@{ Path = (Join-Path $destination $name); Bytes = $bytes; SHA256 = $expected }
    if ($Json) { $result | ConvertTo-Json -Compress } else { $result }
} catch {
    throw "归档失败。源文件保留，临时现场为 $partial。$($_.Exception.Message)"
}
