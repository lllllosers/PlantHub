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
    [string]$ArchiveRoot
)

$ErrorActionPreference = 'Stop'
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
$expected = (Get-FileHash -LiteralPath $source.FullName -Algorithm SHA256).Hash.ToLowerInvariant()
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
            (Get-FileHash -LiteralPath $file -Algorithm SHA256).Hash -ine $expected) {
            throw '备份长度或摘要不一致。'
        }
    }
    $running = if ($RunningPartition -eq 'unknown') { '未知' } else { $RunningPartition }
    $commit = if ($SourceCommit) { $SourceCommit } else { '未知' }
    [IO.File]::WriteAllText((Join-Path $partial 'SHA256SUMS.txt'), "$expected  $name`n")
    [IO.File]::WriteAllText((Join-Path $partial '备份说明.txt'), @"
软件版本 $($versionName.Substring(1))
设备 $device
备份日期 $($BackupDate.ToString('yyyy-MM-dd', [Globalization.CultureInfo]::InvariantCulture))
备份类型 $BackupType
运行分区 $running
源码提交 $commit
文件 $name
大小 $bytes B
SHA-256 $expected
"@)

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
    [pscustomobject]@{ Path = (Join-Path $destination $name); Bytes = $bytes; SHA256 = $expected }
} catch {
    throw "归档失败。源文件保留，临时现场为 $partial。$($_.Exception.Message)"
}
