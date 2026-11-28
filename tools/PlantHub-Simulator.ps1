param(
    [switch]$Stop,
    [switch]$Initialize,
    [switch]$NoBrowser,
    [ValidateRange(1, 65535)][int]$Port = 8080,
    [string]$DataDirectory = ''
)

$ErrorActionPreference = 'Stop'
$plantHubRoot = Split-Path -Parent $PSScriptRoot
$plantHubBuild = Join-Path $plantHubRoot '.pio\build\simulator'
$plantHubExe = Join-Path $plantHubBuild 'PlantHubSimulator.exe'
$plantHubUrl = "http://127.0.0.1:$Port"
$plantHubOutput = Join-Path $plantHubBuild "simulator-$Port.log"
$plantHubErrors = Join-Path $plantHubBuild "simulator-$Port-error.log"

function Read-SimulatorStatus {
    try {
        Invoke-RestMethod -Uri "$plantHubUrl/api/v1/status" -TimeoutSec 1
    } catch {
        $null
    }
}

function Open-SimulatorPage {
    if (!$NoBrowser) {
        try { Start-Process $plantHubUrl }
        catch { Write-Warning "Cannot open the default browser. Open $plantHubUrl manually." }
    }
}

function Show-SimulatorErrors {
    if (Test-Path -LiteralPath $plantHubErrors) {
        Get-Content -LiteralPath $plantHubErrors -Tail 10 | Write-Host
    }
}

try {
    Set-Location -LiteralPath $plantHubRoot
    $plantHubStatus = Read-SimulatorStatus
    if ($Stop) {
        if ($plantHubStatus.mode -ne 'simulation') {
            throw "PlantHub simulation is not responding at $plantHubUrl."
        }
        $plantHubProcess = Get-Process -Id $plantHubStatus.simulatorPid -ErrorAction SilentlyContinue
        if (!$plantHubProcess -or $plantHubProcess.Path -ne $plantHubExe) {
            throw "The service at $plantHubUrl belongs to a different executable."
        }
        $null = $plantHubProcess.Handle
        Invoke-RestMethod -Uri "$plantHubUrl/api/v1/simulation/shutdown" -Method Post -ContentType 'application/json' -Body '{}' -TimeoutSec 3 | Out-Null
        if (!$plantHubProcess.WaitForExit(12000)) {
            throw "The simulator is still settling. See $plantHubErrors."
        }
        if ($plantHubProcess.ExitCode -ne 0) {
            Show-SimulatorErrors
            throw 'The simulator exited without confirming normal settlement.'
        }
        Write-Host 'PlantHub simulation stopped normally.'
        exit 0
    }

    if ($plantHubStatus.mode -eq 'simulation') {
        Write-Host "PlantHub simulation is already running at $plantHubUrl."
        Open-SimulatorPage
        exit 0
    }
    if ([Net.NetworkInformation.IPGlobalProperties]::GetIPGlobalProperties().GetActiveTcpListeners() |
        Where-Object { $_.Port -eq $Port -and $_.Address.ToString() -in @('127.0.0.1', '0.0.0.0', '::') }) {
        throw "Port $Port is already in use. Choose a different port with -Port."
    }

    foreach ($plantHubTool in @('cmake.exe', 'g++.exe', 'mingw32-make.exe')) {
        if (!(Get-Command $plantHubTool -ErrorAction SilentlyContinue)) {
            throw "Missing $plantHubTool on PATH. See docs/DEVELOPMENT.md for the Windows toolchain."
        }
    }
    & cmake.exe -S simulator -B $plantHubBuild -G 'MinGW Makefiles' -DCMAKE_BUILD_TYPE=Release
    if ($LASTEXITCODE -ne 0) { throw 'Simulator configuration failed.' }
    & cmake.exe --build $plantHubBuild --parallel 4
    if ($LASTEXITCODE -ne 0 -or !(Test-Path -LiteralPath $plantHubExe)) { throw 'Simulator build failed.' }

    if (!$DataDirectory) { $DataDirectory = Join-Path $plantHubRoot 'data\simulation' }
    $DataDirectory = [IO.Path]::GetFullPath($DataDirectory)
    $plantHubArgs = @('--port', "$Port", '--data-dir', ('"' + $DataDirectory.TrimEnd('\') + '"'))
    if ($Initialize -or !(Test-Path -LiteralPath $DataDirectory)) {
        $plantHubArgs += '--initialize'
        Write-Host 'Preparing the simulation example data directory.'
    }
    $plantHubProcess = Start-Process -FilePath $plantHubExe -ArgumentList $plantHubArgs -WorkingDirectory $plantHubRoot -WindowStyle Hidden -RedirectStandardOutput $plantHubOutput -RedirectStandardError $plantHubErrors -PassThru
    $plantHubDeadline = [DateTime]::UtcNow.AddSeconds(15)
    do {
        if ($plantHubProcess.HasExited) {
            Show-SimulatorErrors
            throw "Simulator exited with code $($plantHubProcess.ExitCode)."
        }
        $plantHubStatus = Read-SimulatorStatus
        if ($plantHubStatus.mode -eq 'simulation' -and $plantHubStatus.simulatorPid -eq $plantHubProcess.Id) {
            if ($plantHubStatus.bootStatus -eq 'ready') {
                Write-Host "PlantHub simulation is ready at $plantHubUrl."
                Open-SimulatorPage
                exit 0
            }
            if ($plantHubStatus.bootStatus -in @('storage_unavailable', 'accounting_binding_conflict')) {
                Write-Warning "Storage needs attention. Diagnostics remain available at $plantHubUrl."
                Open-SimulatorPage
                exit 1
            }
        }
        Start-Sleep -Milliseconds 200
    } while ([DateTime]::UtcNow -lt $plantHubDeadline)
    Show-SimulatorErrors
    throw "Startup did not reach ready state at $plantHubUrl. See $plantHubErrors."
} catch {
    Write-Host $_.Exception.Message
    exit 1
}
