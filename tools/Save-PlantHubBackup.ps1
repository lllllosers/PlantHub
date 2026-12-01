[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$SourceFile,
    [Parameter(Mandatory)][ValidateRange(1, 99)][int]$DeviceNumber,
    [Parameter(Mandatory)][ValidatePattern('^[A-Za-z0-9][A-Za-z0-9-]{0,31}$')][string]$Stage,
    [Parameter(Mandatory)][ValidatePattern('^[a-fA-F0-9]{8,16}$')][string]$FirmwareHash,
    [Parameter(Mandatory)][ValidateSet('full-flash', 'app0', 'app1', 'coredump')][string]$BackupType
)

$ErrorActionPreference = 'Stop'
$source = Get-Item -LiteralPath $SourceFile
if ($source -isnot [IO.FileInfo] -or $source.Length -eq 0) { throw '备份源必须是非空文件。' }
$bytes = $source.Length
$root = Join-Path (Split-Path -Parent $PSScriptRoot) 'backups'
if ($source.FullName.StartsWith($root + [IO.Path]::DirectorySeparatorChar, [StringComparison]::OrdinalIgnoreCase)) {
    throw '请从尚未归档的文件创建备份，既有备份保持在原位置。'
}

$folder = Join-Path $root ('{0:D2}号主控' -f $DeviceNumber)
[void][IO.Directory]::CreateDirectory($folder)
$stamp = Get-Date -Format 'yyyyMMdd-HHmmssfff'
$name = '{0}_{1}_{2}_{3}.bin' -f $stamp, $Stage, $FirmwareHash.ToLowerInvariant(), $BackupType.ToLowerInvariant()
$destination = Join-Path $folder $name
$partial = Join-Path $folder ('.' + [guid]::NewGuid().ToString('N') + '.partial')
$expected = (Get-FileHash -LiteralPath $source.FullName -Algorithm SHA256).Hash

try {
    [IO.File]::Copy($source.FullName, $partial)
    if ((Get-FileHash -LiteralPath $partial -Algorithm SHA256).Hash -ne $expected) {
        throw '归档副本校验失败，源文件保留。'
    }
    [IO.File]::Move($partial, $destination)
    if ((Get-FileHash -LiteralPath $destination -Algorithm SHA256).Hash -ne $expected -or
        (Get-FileHash -LiteralPath $source.FullName -Algorithm SHA256).Hash -ne $expected) {
        throw '移动后校验不一致，源文件保留。'
    }
    Remove-Item -LiteralPath $source.FullName
    [pscustomobject]@{ Path = $destination; Bytes = $bytes; SHA256 = $expected.ToLowerInvariant() }
} finally {
    if ([IO.File]::Exists($partial)) { [IO.File]::Delete($partial) }
}
