# Run Scampi's opt-in live integration suites.
#
# Secrets are read from the environment or from a private env file. They are
# never printed. RDP remains a manual smoke checklist because it opens a window.
param(
    [switch]$Ssh,
    [switch]$Bitwarden,
    [switch]$All,
    [string]$EnvFile,
    [switch]$RdpCheck,
    [switch]$DryRun,
    [switch]$Help
)

$ErrorActionPreference = 'Stop'
$script:Ran = $false

$RootDir = Split-Path -Parent $PSScriptRoot
if (-not $EnvFile) {
    $EnvFile = [Environment]::GetEnvironmentVariable('SCAMPI_LIVE_ENV', 'Process')
}
if (-not $EnvFile) {
    $defaultEnv = Join-Path $PSScriptRoot 'live-test.env'
    if (Test-Path -LiteralPath $defaultEnv -PathType Leaf) {
        $EnvFile = $defaultEnv
    }
}
if ($EnvFile -and -not [System.IO.Path]::IsPathRooted($EnvFile)) {
    $EnvFile = Join-Path (Get-Location).Path $EnvFile
}
Set-Location -LiteralPath $RootDir

function Show-Usage {
    Write-Host @'
Usage: scripts\live-tests.ps1 [options]

Options:
  -Ssh                 run the live SSH/SFTP test
  -Bitwarden           run the read-only Bitwarden/Vaultwarden test
  -All                 run both live suites
  -EnvFile FILE        load variables from FILE before checking them
  -RdpCheck            print external RDP binaries and the manual checklist
  -DryRun              validate configuration and print commands only
  -Help                show this help

Without -EnvFile, SCAMPI_LIVE_ENV or scripts\live-test.env is loaded.
With no mode option, configured suites are detected from the environment:
  SCAMPI_TEST_SSH_HOST/USER + SCAMPI_TEST_SSH_PASSWORD or _KEY
  SCAMPI_TEST_BW_SESSION

Required SSH variables:
  SCAMPI_TEST_SSH_HOST, SCAMPI_TEST_SSH_USER
  SCAMPI_TEST_SSH_PASSWORD or SCAMPI_TEST_SSH_KEY
Optional:
  SCAMPI_TEST_SSH_PORT (default 22), SCAMPI_TEST_SSH_PASSPHRASE

Required Bitwarden variable:
  SCAMPI_TEST_BW_SESSION

Examples:
  .\scripts\live-tests.ps1 -Ssh
  .\scripts\live-tests.ps1 -EnvFile "$env:USERPROFILE\.config\scampi-live.env" -All
  .\scripts\live-tests.ps1 -RdpCheck
'@
}

function Fail-Missing([string]$Message) {
    [Console]::Error.WriteLine($Message)
    exit 2
}

function Get-Env([string]$Name) {
    return [Environment]::GetEnvironmentVariable($Name, 'Process')
}

function Test-RequiredVars([string[]]$Names) {
    $missing = $false
    foreach ($name in $Names) {
        if ([string]::IsNullOrEmpty((Get-Env $name))) {
            [Console]::Error.WriteLine("missing required variable: $name")
            $missing = $true
        }
    }
    return (-not $missing)
}

function Import-EnvFile([string]$Path) {
    if (-not (Test-Path -LiteralPath $Path -PathType Leaf)) {
        Fail-Missing "env file not found: $Path"
    }
    foreach ($rawLine in Get-Content -LiteralPath $Path) {
        $line = $rawLine.Trim()
        if ($line.Length -eq 0 -or $line.StartsWith('#')) {
            continue
        }
        if ($line -match '^export\s+') {
            $line = $line.Substring(7).TrimStart()
        }
        $separator = $line.IndexOf('=')
        if ($separator -lt 1) {
            continue
        }
        $name = $line.Substring(0, $separator).Trim()
        $value = $line.Substring($separator + 1).Trim()
        if ($value.Length -ge 2) {
            $first = $value.Substring(0, 1)
            $last = $value.Substring($value.Length - 1, 1)
            if (($first -eq '"' -and $last -eq '"') -or
                ($first -eq "'" -and $last -eq "'")) {
                $value = $value.Substring(1, $value.Length - 2)
            }
        }
        [Environment]::SetEnvironmentVariable($name, $value, 'Process')
    }
}

function Test-SshConfigured {
    $hostName = Get-Env 'SCAMPI_TEST_SSH_HOST'
    $userName = Get-Env 'SCAMPI_TEST_SSH_USER'
    $password = Get-Env 'SCAMPI_TEST_SSH_PASSWORD'
    $key = Get-Env 'SCAMPI_TEST_SSH_KEY'
    return (-not [string]::IsNullOrEmpty($hostName)) -and
        (-not [string]::IsNullOrEmpty($userName)) -and
        ((-not [string]::IsNullOrEmpty($password)) -or
         (-not [string]::IsNullOrEmpty($key)))
}

function Confirm-SshConfig {
    if (-not (Test-RequiredVars -Names @('SCAMPI_TEST_SSH_HOST', 'SCAMPI_TEST_SSH_USER'))) {
        return $false
    }
    $password = Get-Env 'SCAMPI_TEST_SSH_PASSWORD'
    $key = Get-Env 'SCAMPI_TEST_SSH_KEY'
    if ([string]::IsNullOrEmpty($password) -and [string]::IsNullOrEmpty($key)) {
        [Console]::Error.WriteLine('missing SCAMPI_TEST_SSH_PASSWORD or SCAMPI_TEST_SSH_KEY')
        return $false
    }
    if (-not [string]::IsNullOrEmpty($password) -and -not [string]::IsNullOrEmpty($key)) {
        [Console]::Error.WriteLine('warning: both SSH password and key are set; key authentication wins')
    }
    if (-not [string]::IsNullOrEmpty($key) -and -not (Test-Path -LiteralPath $key -PathType Leaf)) {
        [Console]::Error.WriteLine("SSH key file not found: $key")
        return $false
    }
    return $true
}

function Confirm-BitwardenConfig {
    if (-not (Test-RequiredVars -Names @('SCAMPI_TEST_BW_SESSION'))) {
        return $false
    }
    if (-not (Get-Command bw -ErrorAction SilentlyContinue)) {
        [Console]::Error.WriteLine('bw CLI not found on PATH')
        return $false
    }
    return $true
}

function Invoke-Cargo([string[]]$Arguments) {
    if (-not (Get-Command cargo -ErrorAction SilentlyContinue)) {
        Fail-Missing 'cargo not found on PATH'
    }
    if ($DryRun) {
        Write-Host ("would run: cargo " + ($Arguments -join ' '))
        return
    }
    & cargo @Arguments
    if ($LASTEXITCODE -ne 0) {
        throw "cargo failed with exit code $LASTEXITCODE"
    }
}

function Invoke-SshSuite {
    if (-not (Confirm-SshConfig)) {
        exit 2
    }
    Write-Host '== live SSH/SFTP =='
    Invoke-Cargo -Arguments @('test', '-p', 'scampi-ssh', '--test', 'live', '--', '--ignored', '--nocapture')
    $script:Ran = $true
}

function Invoke-BitwardenSuite {
    if (-not (Confirm-BitwardenConfig)) {
        exit 2
    }
    Write-Host '== read-only Bitwarden/Vaultwarden =='
    Invoke-Cargo -Arguments @('test', '-p', 'scampi-bitwarden', '--test', 'live', '--', '--ignored', '--nocapture')
    $script:Ran = $true
}

function Show-RdpCheck {
    Write-Host '== RDP backend check =='
    $found = $false
    foreach ($binary in @('xfreerdp', 'wfreerdp', 'mstsc')) {
        $command = Get-Command $binary -ErrorAction SilentlyContinue
        if ($command) {
            Write-Host "found: $binary ($($command.Source))"
            $found = $true
        }
    }
    if (-not $found) {
        Write-Host 'no RDP backend found on PATH'
    }
    Write-Host 'RDP is a GUI process; follow the manual checklist in:'
    Write-Host '  docs/en/integration-testing.md#live-rdp-smoke-test'
    Write-Host '  docs/it/test-integrazione.md#smoke-test-rdp-live'
}

if ($Help) {
    Show-Usage
    exit 0
}

if ($EnvFile) {
    Import-EnvFile $EnvFile
}

if ($All -or ($Ssh -and $Bitwarden)) {
    Invoke-SshSuite
    Invoke-BitwardenSuite
}
elseif ($Ssh) {
    Invoke-SshSuite
}
elseif ($Bitwarden) {
    Invoke-BitwardenSuite
}
else {
    if (Test-SshConfigured) {
        Invoke-SshSuite
    }
    if (-not [string]::IsNullOrEmpty((Get-Env 'SCAMPI_TEST_BW_SESSION'))) {
        Invoke-BitwardenSuite
    }
    if (-not $script:Ran -and -not $RdpCheck) {
        [Console]::Error.WriteLine('no live suite configured; set SSH or Bitwarden variables or pass -Ssh/-Bitwarden')
        Show-Usage
        exit 2
    }
}

if ($RdpCheck) {
    Show-RdpCheck
}

if ($script:Ran) {
    Write-Host 'Live suites completed. Record the endpoint versions in the Phase G checklist.'
}
