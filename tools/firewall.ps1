<#
.SYNOPSIS
    Adds (or removes) the Windows Firewall rules lanrd-host needs.

.DESCRIPTION
    Creates two inbound allow rules on the Private network profile only:
      - TCP control_port (default 9002): the phone's control connection.
      - UDP input_port   (default 9001): the phone's INPUT and NACK datagrams.
    Video goes out from input_port and needs no inbound rule. The ports are read from
    config.json in the data directory (default %APPDATA%\lanrd), so a changed port is picked up
    by running the script again.

    The rules are in the group "lanrd"; running the script again replaces them. Changing the
    firewall needs an elevated (administrator) PowerShell. -DryRun only prints what would be
    done and works without elevation.

.EXAMPLE
    # In an administrator PowerShell, from the repository root:
    tools\firewall.ps1
.EXAMPLE
    tools\firewall.ps1 -Remove
.EXAMPLE
    tools\firewall.ps1 -DryRun -DataDir tests\e2e\data
#>
param(
    [string]$DataDir = (Join-Path $env:APPDATA 'lanrd'),
    [switch]$Remove,
    [switch]$DryRun
)

$ErrorActionPreference = 'Stop'
$group = 'lanrd'

# --- Ports from config.json (same defaults as the host) ---
$controlPort = 9002
$inputPort = 9001
$configFile = Join-Path $DataDir 'config.json'
if (Test-Path $configFile) {
    $config = Get-Content $configFile -Raw | ConvertFrom-Json
    if ($null -ne $config.control_port) { $controlPort = [int]$config.control_port }
    if ($null -ne $config.input_port) { $inputPort = [int]$config.input_port }
} else {
    Write-Host "No $configFile yet; using the default ports."
}
foreach ($p in $controlPort, $inputPort) {
    if ($p -lt 1 -or $p -gt 65535) { throw "invalid port $p in $configFile" }
}

$rules = @(
    @{ Name = 'lanrd-control-tcp'; DisplayName = "lanrd control (TCP $controlPort)"; Protocol = 'TCP'; Port = $controlPort },
    @{ Name = 'lanrd-input-udp'; DisplayName = "lanrd input and NACK (UDP $inputPort)"; Protocol = 'UDP'; Port = $inputPort }
)

if ($DryRun) {
    Write-Host "Dry run: no changes."
    Write-Host "Would remove every existing rule in group '$group'."
    if (-not $Remove) {
        foreach ($r in $rules) {
            Write-Host ("Would add: {0} | inbound allow {1} {2} | profile Private" -f $r.DisplayName, $r.Protocol, $r.Port)
        }
    }
    exit 0
}

$principal = [Security.Principal.WindowsPrincipal][Security.Principal.WindowsIdentity]::GetCurrent()
if (-not $principal.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)) {
    Write-Host "Run this script from an administrator PowerShell (it changes Windows Firewall)."
    exit 1
}

$existing = @(Get-NetFirewallRule -Group $group -ErrorAction SilentlyContinue)
if ($existing.Count -gt 0) {
    $existing | Remove-NetFirewallRule
    Write-Host "Removed $($existing.Count) existing lanrd rule(s)."
}
if ($Remove) {
    Write-Host "Done: no lanrd firewall rules remain."
    exit 0
}

foreach ($r in $rules) {
    New-NetFirewallRule -Name $r.Name -DisplayName $r.DisplayName -Group $group `
        -Direction Inbound -Action Allow -Profile Private `
        -Protocol $r.Protocol -LocalPort $r.Port | Out-Null
    Write-Host "Added: $($r.DisplayName), inbound, Private profile."
}

$private = @(Get-NetConnectionProfile -ErrorAction SilentlyContinue | Where-Object NetworkCategory -eq 'Private')
if ($private.Count -eq 0) {
    Write-Host ("Warning: no network connection is set to Private, so these rules don't apply yet. " +
        "In Settings > Network & internet, open your Wi-Fi or Ethernet network and set " +
        "'Network profile type' to Private.")
} else {
    Write-Host ("Private networks: " + (($private | ForEach-Object { $_.InterfaceAlias }) -join ', '))
}
