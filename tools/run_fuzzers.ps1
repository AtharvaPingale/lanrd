<#
.SYNOPSIS
    Runs the libFuzzer targets for a fixed time each.

.DESCRIPTION
    Build first with the windows-fuzz preset:
        cd host; cmake --preset windows-fuzz; cmake --build --preset windows-fuzz
    Then run this from the same x64 Visual Studio Developer PowerShell (the ASan runtime DLL is
    found through its PATH). Each fuzzer keeps a corpus in host\out\fuzz\<name>\corpus, so later
    runs start from what earlier runs found; crash inputs go to host\out\fuzz\<name>\artifacts.
    Exits 1 if any fuzzer crashed or failed a check.

.EXAMPLE
    tools\run_fuzzers.ps1                      # every fuzzer, 120 s each
    tools\run_fuzzers.ps1 -Seconds 10 -Name fuzz_udp
#>
[CmdletBinding()]
param(
    [int]$Seconds = 120,
    [string[]]$Name = @('fuzz_control', 'fuzz_udp', 'fuzz_rtp', 'fuzz_pairing_uri')
)

Set-StrictMode -Version 2.0
$ErrorActionPreference = 'Stop'

$hostDir = Join-Path (Split-Path -Parent $PSScriptRoot) 'host'
$binDir = Join-Path $hostDir 'out\build\windows-fuzz\fuzz'
$workDir = Join-Path $hostDir 'out\fuzz'

if (-not (Get-Command cl -CommandType Application -ErrorAction SilentlyContinue)) {
    Write-Error 'Run this from an x64 Visual Studio Developer PowerShell (cl is not on PATH).'
}

$results = @()
foreach ($fuzzer in $Name) {
    $exe = Join-Path $binDir "$fuzzer.exe"
    if (-not (Test-Path $exe)) {
        Write-Error "$exe not found. Build the windows-fuzz preset first."
    }
    $corpus = Join-Path $workDir "$fuzzer\corpus"
    $artifacts = Join-Path $workDir "$fuzzer\artifacts"
    New-Item -ItemType Directory -Force $corpus, $artifacts | Out-Null

    Write-Host "=== $fuzzer for $Seconds s"
    # libFuzzer wants the artifact prefix to end with a path separator.
    & $exe $corpus "-max_total_time=$Seconds" '-print_final_stats=1' "-artifact_prefix=$artifacts\"
    $code = $LASTEXITCODE
    $count = @(Get-ChildItem $corpus -File).Count
    $results += [pscustomobject]@{
        Fuzzer = $fuzzer
        Result = $(if ($code -eq 0) { 'PASS' } else { "FAIL (exit $code)" })
        Corpus = $count
    }
}

$results | Format-Table -AutoSize | Out-String | Write-Host
if (@($results | Where-Object { $_.Result -ne 'PASS' }).Count -gt 0) {
    exit 1
}
exit 0
