<#
.SYNOPSIS
    Runs one loopback end-to-end scenario and checks its pass criteria.

.DESCRIPTION
    Uses its own data directory (tests\e2e\data by default) so the real pairing isn't touched.
    On first use it writes a config.json with allow_loopback and dedicated ports
    (19002/19001/15004), pairs the test client with `lanrd-host pair --yes --ip 127.0.0.1`
    (the test client keeps its credentials in device.txt), and runs `probe` if there is no
    probe.json. Then it
    starts `lanrd-host run`, runs lanrd-test-client for the scenario, stops the host, and checks
    the client's result.* lines, ffprobe's frame count and the host log.

    Needs a GPU encoder and an interactive desktop, so CI never runs it. Registered as ctest
    tests labeled e2e; run them with `ctest --preset windows-release-e2e`.

.EXAMPLE
    tools\run_e2e.ps1 -Scenario clean -HostExe host\out\build\windows-release\lanrd-host.exe `
        -ClientExe host\out\build\windows-release\tools\test_client\lanrd-test-client.exe
#>
param(
    [Parameter(Mandatory)]
    [ValidateSet('clean', 'random-loss', 'burst-loss', 'whole-frame-loss', 'baseline', 'restart',
        'replacement', 'abrupt-reconnect', 'input')]
    [string]$Scenario,
    [Parameter(Mandatory)][string]$HostExe,
    [Parameter(Mandatory)][string]$ClientExe,
    [string]$DataDir = '',  # Default: tests\e2e\data in the repository.
    [int]$Seconds = 10
)

# 'Continue': Windows PowerShell 5.1 turns a native program's stderr lines (lanrd-host logs
# there) into errors, which 'Stop' would make fatal. Exit codes are checked explicitly.
$ErrorActionPreference = 'Continue'
if (-not $DataDir) {
    # $PSScriptRoot isn't set yet in a parameter default under Windows PowerShell 5.1.
    $DataDir = Join-Path (Split-Path -Parent $MyInvocation.MyCommand.Path) '..\tests\e2e\data'
}
# ffmpeg/ffprobe may have been installed after this shell started.
$env:Path = [Environment]::GetEnvironmentVariable('Path', 'Machine') + ';' +
    [Environment]::GetEnvironmentVariable('Path', 'User')

$failures = [System.Collections.Generic.List[string]]::new()
function Check([bool]$ok, [string]$what) {
    if ($ok) { Write-Host "  PASS  $what" } else { Write-Host "  FAIL  $what"; $failures.Add($what) }
}

# --- Data directory: pairing, probe, config ---
New-Item -ItemType Directory -Force $DataDir | Out-Null
$DataDir = (Resolve-Path $DataDir).Path
$outDir = Join-Path $DataDir 'out'
New-Item -ItemType Directory -Force $outDir | Out-Null
$credFile = Join-Path $DataDir 'device.txt'

$configFile = Join-Path $DataDir 'config.json'
$config = if (Test-Path $configFile) { Get-Content $configFile -Raw | ConvertFrom-Json } else { [pscustomobject]@{} }
foreach ($kv in @{ allow_loopback = $true; control_port = 19002; input_port = 19001; rtp_port = 15004 }.GetEnumerator()) {
    $config | Add-Member -NotePropertyName $kv.Key -NotePropertyValue $kv.Value -Force
}
[IO.File]::WriteAllText($configFile, ($config | ConvertTo-Json))

# Pairing: `pair` listens on the control port and prints a one-time URI; the test
# client pairs with it and `--yes` stands in for the person who would approve the phone.
if (-not (Test-Path (Join-Path $DataDir 'devices.bin')) -or -not (Test-Path $credFile)) {
    Remove-Item (Join-Path $DataDir 'devices.bin'), $credFile -ErrorAction SilentlyContinue
    $pairOutFile = Join-Path $outDir 'pair-host.txt'
    Remove-Item $pairOutFile -ErrorAction SilentlyContinue
    $pairProc = Start-Process -FilePath $HostExe `
        -ArgumentList @('--data-dir', "`"$DataDir`"", 'pair', '--ip', '127.0.0.1', '--yes', '--wait', '60') `
        -RedirectStandardOutput $pairOutFile -RedirectStandardError (Join-Path $outDir 'pair-host-err.txt') `
        -PassThru -WindowStyle Hidden
    $uri = ''
    for ($i = 0; $i -lt 100 -and -not $uri -and -not $pairProc.HasExited; $i++) {
        Start-Sleep -Milliseconds 100
        if (Test-Path $pairOutFile) { $uri = [regex]::Match((Get-Content $pairOutFile -Raw), 'lanrd://pair\?\S+').Value }
    }
    if (-not $uri) { throw "pair printed no URI (see $pairOutFile)" }
    & $ClientExe --uri $uri --pair-out $credFile | Out-Null
    $pairClientExit = $LASTEXITCODE
    $null = $pairProc.WaitForExit(10000)
    if ($pairClientExit -ne 0 -or -not (Test-Path $credFile)) { throw "pairing the test client failed" }
}

if (-not (Test-Path (Join-Path $DataDir 'probe.json'))) {
    Write-Host "Running 'probe' once for this data directory..."
    & $HostExe --data-dir $DataDir probe | Out-Null
    if ($LASTEXITCODE -ne 0) { throw "probe found no working encoder" }
}

# --- Scenario ---
# @(...): a one-element result would otherwise become a plain string and splat as characters.
$clientArgs = @(switch ($Scenario) {
    'clean' { @() }
    'random-loss' { @('--drop-pct', '1') }
    'burst-loss' { @('--drop-pct', '5', '--drop-burst', '4') }
    'whole-frame-loss' { @('--drop-frame-pct', '1') }
    'baseline' { @('--drop-pct', '1', '--no-nack') }
    'restart' { @('--restart-test') }
    'replacement' { @('--replace-test') }
    'abrupt-reconnect' { @('--abrupt-reconnect') }
    'input' { @('--input-test') }  # Moves the real cursor (restored afterwards).
})
$video = Join-Path $outDir "$Scenario.h264"
$hostLog = Join-Path $outDir "$Scenario-host.log"
$clientLog = Join-Path $outDir "$Scenario-client.log"
Remove-Item $video, $hostLog, $clientLog -ErrorAction SilentlyContinue

Write-Host "e2e $Scenario ($Seconds s)"
$hostProc = Start-Process -FilePath $HostExe -ArgumentList @('--data-dir', "`"$DataDir`"", 'run') `
    -RedirectStandardError $hostLog -PassThru -WindowStyle Hidden
try {
    # Wait for the control port.
    $listening = $false
    for ($i = 0; $i -lt 100 -and -not $hostProc.HasExited; $i++) {
        try {
            $tcp = [Net.Sockets.TcpClient]::new()
            $tcp.Connect('127.0.0.1', 19002)
            $tcp.Close()
            $listening = $true
            break
        } catch { Start-Sleep -Milliseconds 100 }
    }
    if (-not $listening) { throw "lanrd-host did not start listening (see $hostLog)" }
    # That probe connection is closed before its handshake; let the host notice.
    Start-Sleep -Milliseconds 300

    & $ClientExe --device $credFile --seconds $Seconds --out $video @clientArgs *> $clientLog
    $clientExit = $LASTEXITCODE
    Start-Sleep -Milliseconds 1500  # Let the host log the session end and flush.
} finally {
    if (-not $hostProc.HasExited) { Stop-Process -Id $hostProc.Id -Force }
}

# --- Results ---
$r = @{}
foreach ($line in Get-Content $clientLog) {
    if ($line -match '^result\.([a-z_0-9]+)=(.*)$') { $r[$Matches[1]] = $Matches[2] }
}
function Num([string]$key) { if ($r.ContainsKey($key)) { [double]$r[$key] } else { -1 } }
$emitted = Num 'frames_emitted'
$unrecovered = Num 'frames_unrecovered'
$rate = if ($emitted + $unrecovered -gt 0) { $unrecovered / ($emitted + $unrecovered) } else { 1 }

$probeLine = (& ffprobe -v error -count_frames -select_streams v:0 `
        -show_entries stream=width,height,nb_read_frames -of csv=p=0 $video 2>$null) | Select-Object -First 1
$probeOk = $LASTEXITCODE -eq 0 -and $probeLine -match '^(\d+),(\d+),(\d+)'
$probeW = if ($probeOk) { [int]$Matches[1] } else { 0 }
$probeH = if ($probeOk) { [int]$Matches[2] } else { 0 }
$probeFrames = if ($probeOk) { [int]$Matches[3] } else { 0 }
$hostErrors = @(Select-String -Path $hostLog -Pattern ' (error|critical) ' -ErrorAction SilentlyContinue)

Write-Host ("  frames emitted {0}, unrecovered {1} ({2:P2}), ffprobe {3}, aead failures {4}" -f `
        $emitted, $unrecovered, $rate, $probeLine, (Num 'aead_failures'))
Check ($clientExit -eq 0 -and $r['ok'] -eq 'true') "the session ran for $Seconds s (client exit $clientExit)"
Check ((Num 'aead_failures') -eq 0) 'zero AEAD failures'
Check ($hostErrors.Count -eq 0) "no error or critical lines in the host log ($($hostErrors.Count))"
Check $probeOk 'the output decodes with ffprobe'

switch ($Scenario) {
    'clean' {
        Check ($probeW -eq (Num 'width') -and $probeH -eq (Num 'height')) `
            "ffprobe size ${probeW}x${probeH} matches the monitor ($($r['width'])x$($r['height']))"
        $need = [math]::Ceiling(0.9 * $Seconds * (Num 'fps'))
        Check ($probeFrames -ge $need) "nb_read_frames $probeFrames >= $need"
    }
    'random-loss' { Check ($rate -le 0.002) ('unrecovered {0:P2} <= 0.2%' -f $rate) }
    'burst-loss' { Check ($rate -le 0.005) ('unrecovered {0:P2} <= 0.5%' -f $rate) }
    'whole-frame-loss' {
        Check ((Num 'frames_dropped_detected') -eq (Num 'frames_dropped_sim')) `
            "every dropped frame detected ($($r['frames_dropped_detected'])/$($r['frames_dropped_sim']))"
        Check ($rate -le 0.002) ('unrecovered {0:P2} <= 0.2%' -f $rate)
    }
    'baseline' { Write-Host ('  baseline unrecovered rate without NACK: {0:P2}' -f $rate) }
    'restart' { Check ($r['restart_ok'] -eq 'true') 'new epoch starts at first_frame_id with a keyframe' }
    'replacement' {
        Check ($r['replace_ok'] -eq 'true') 'first connection closed; new session at epoch 1, frame 0'
    }
    'abrupt-reconnect' { Check ($r['abrupt_ok'] -eq 'true') 'the new session streams normally' }
    'input' { Check ($r['input_ok'] -eq 'true') 'MOUSE_ABS lands on the monitor corners and center (+-1 px)' }
}

if ($failures.Count -gt 0) {
    Write-Host "e2e $Scenario FAILED ($($failures.Count)); logs in $outDir"
    exit 1
}
Write-Host "e2e $Scenario passed"
exit 0
