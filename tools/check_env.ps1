<#
.SYNOPSIS
    Checks that the tools needed to build lanrd are installed.

.DESCRIPTION
    Prints a PASS/FAIL table and exits with code 1 if any required check fails.
    Run it from an x64 Visual Studio Developer PowerShell (see docs/setup.md).
    Works in Windows PowerShell 5.1 and PowerShell 7.
#>
[CmdletBinding()]
param()

Set-StrictMode -Version 2.0
$ErrorActionPreference = 'Stop'

$script:Results = New-Object System.Collections.Generic.List[object]

function Add-Result {
    param([string]$Check, [string]$Status, [string]$Detail, [bool]$Required = $true)
    $script:Results.Add([pscustomobject]@{
        Check    = $Check
        Status   = $Status
        Required = $Required
        Detail   = $Detail
    })
}

function Find-Exe {
    param([string]$Name)
    $cmd = Get-Command $Name -CommandType Application -ErrorAction SilentlyContinue | Select-Object -First 1
    if ($cmd) { return $cmd.Source }
    return $null
}

function Invoke-Tool {
    # Runs a native program and returns its combined stdout and stderr, or $null if it can't run.
    # Uses Process directly because redirecting a native command's stderr in Windows PowerShell 5.1
    # raises errors under $ErrorActionPreference = 'Stop'.
    param([string]$Path, [string[]]$Arguments = @(), [int]$TimeoutMs = 20000)
    $psi = New-Object System.Diagnostics.ProcessStartInfo
    $psi.FileName = $Path
    $psi.Arguments = ($Arguments -join ' ')
    $psi.UseShellExecute = $false
    $psi.RedirectStandardOutput = $true
    $psi.RedirectStandardError = $true
    $psi.CreateNoWindow = $true
    try {
        $proc = [System.Diagnostics.Process]::Start($psi)
    } catch {
        return $null
    }
    $stdout = $proc.StandardOutput.ReadToEndAsync()
    $stderr = $proc.StandardError.ReadToEndAsync()
    if (-not $proc.WaitForExit($TimeoutMs)) {
        try { $proc.Kill() } catch { }
        return $null
    }
    return $stdout.Result + "`n" + $stderr.Result
}

function Get-VersionFrom {
    # Returns the first regex group 1 match in $Text as a [version], or $null.
    param([string]$Text, [string]$Pattern)
    if (-not $Text) { return $null }
    $m = [regex]::Match($Text, $Pattern)
    if (-not $m.Success) { return $null }
    $raw = $m.Groups[1].Value
    if ($raw -notmatch '\.') { $raw = "$raw.0" }
    try { return [version]$raw } catch { return $null }
}

function Get-FirstLine {
    param([string]$Text)
    if (-not $Text) { return '' }
    return ($Text.Trim() -split "`r?`n")[0].Trim()
}

# --- 1. Developer shell and MSVC -------------------------------------------------------------
$cl = Find-Exe 'cl'
if (-not $cl) {
    Add-Result 'Developer shell (cl)' 'FAIL' 'cl.exe not on PATH. Open an x64 Developer PowerShell (docs/setup.md, step 1).'
} else {
    $banner = Invoke-Tool $cl
    $clVer = Get-VersionFrom $banner 'Version (\d+\.\d+\.\d+)'
    $archMatch = [regex]::Match([string]$banner, 'for (x64|x86|ARM64|ARM)')
    $arch = if ($archMatch.Success) { $archMatch.Groups[1].Value } else { 'unknown' }
    $vsVer = if ($env:VSCMD_VER) { $env:VSCMD_VER } else { 'unknown' }
    $detail = "MSVC $clVer targeting $arch (VS $vsVer)"
    if ($arch -ne 'x64') {
        Add-Result 'Developer shell (cl)' 'FAIL' "$detail. Needs x64: use Launch-VsDevShell.ps1 -Arch amd64."
    } else {
        Add-Result 'Developer shell (cl)' 'PASS' $detail
    }
}

# --- 2. CMake ---------------------------------------------------------------------------------
$cmake = Find-Exe 'cmake'
if (-not $cmake) {
    Add-Result 'CMake >= 3.25' 'FAIL' 'cmake not on PATH (install "C++ CMake tools for Windows").'
} else {
    $v = Get-VersionFrom (Invoke-Tool $cmake @('--version')) 'cmake version (\d+\.\d+(?:\.\d+)?)'
    if ($v -and $v -ge [version]'3.25') {
        Add-Result 'CMake >= 3.25' 'PASS' "$v at $cmake"
    } else {
        Add-Result 'CMake >= 3.25' 'FAIL' "found version '$v' at $cmake"
    }
}

# --- 3. Ninja ---------------------------------------------------------------------------------
$ninja = Find-Exe 'ninja'
if (-not $ninja) {
    Add-Result 'Ninja' 'FAIL' 'ninja not on PATH (install "C++ CMake tools for Windows").'
} else {
    $v = Get-FirstLine (Invoke-Tool $ninja @('--version'))
    Add-Result 'Ninja' 'PASS' "$v at $ninja"
}

# --- 4. vcpkg ---------------------------------------------------------------------------------
$vcpkg = $null
if ($env:VCPKG_ROOT -and (Test-Path (Join-Path $env:VCPKG_ROOT 'vcpkg.exe'))) {
    $vcpkg = Join-Path $env:VCPKG_ROOT 'vcpkg.exe'
} else {
    $vcpkg = Find-Exe 'vcpkg'
}
if (-not $vcpkg) {
    Add-Result 'vcpkg' 'FAIL' 'Not found via VCPKG_ROOT or PATH (install the "vcpkg package manager" VS component).'
} else {
    $v = Get-FirstLine (Invoke-Tool $vcpkg @('version'))
    $root = if ($env:VCPKG_ROOT) { "VCPKG_ROOT=$env:VCPKG_ROOT" } else { 'VCPKG_ROOT not set' }
    Add-Result 'vcpkg' 'PASS' "$v ($root)"
}

# --- 5. git -----------------------------------------------------------------------------------
$git = Find-Exe 'git'
if (-not $git) {
    Add-Result 'git' 'FAIL' 'git not on PATH.'
} else {
    Add-Result 'git' 'PASS' (Get-FirstLine (Invoke-Tool $git @('--version')))
}

# --- 6. FFmpeg and ffprobe --------------------------------------------------------------------
# FFmpeg 7.x ships libavformat 61, so "libavformat >= 61" means FFmpeg >= 7.0. This also works
# for date-stamped git builds, whose version string has no release number.
foreach ($tool in 'ffmpeg', 'ffprobe') {
    $exe = Find-Exe $tool
    $label = "$tool >= 7.0"
    if (-not $exe) {
        Add-Result $label 'FAIL' "$tool not on PATH (winget install --id Gyan.FFmpeg -e)."
        continue
    }
    $text = Invoke-Tool $exe @('-hide_banner', '-version')
    $first = Get-FirstLine $text
    $lavf = Get-VersionFrom $text 'libavformat\s+(\d+)\.'
    if ($lavf -and $lavf.Major -ge 61) {
        Add-Result $label 'PASS' "$first (libavformat $($lavf.Major))"
    } else {
        Add-Result $label 'FAIL' "$first (libavformat '$lavf'; needs 61 or newer)"
    }

    if ($tool -eq 'ffmpeg') {
        $filters = Invoke-Tool $exe @('-hide_banner', '-filters')
        if ($filters -and $filters -match '\sddagrab\s') {
            Add-Result 'ffmpeg ddagrab filter' 'PASS' 'present'
        } else {
            Add-Result 'ffmpeg ddagrab filter' 'FAIL' 'ddagrab not listed by ffmpeg -filters (use the gyan.dev full build).'
        }

        $encoders = Invoke-Tool $exe @('-hide_banner', '-encoders')
        $found = @()
        foreach ($enc in 'h264_nvenc', 'h264_amf', 'h264_qsv', 'libx264') {
            if ($encoders -and $encoders -match "\s$enc\s") { $found += $enc }
        }
        if ($found.Count -gt 0) {
            Add-Result 'ffmpeg H.264 encoders' 'PASS' (($found -join ', ') + ' (listed; lanrd-host probe tests which ones work)')
        } else {
            Add-Result 'ffmpeg H.264 encoders' 'FAIL' 'None of h264_nvenc, h264_amf, h264_qsv, libx264 listed.'
        }
    }
}

# --- 7. Java ----------------------------------------------------------------------------------
$java = $null
$javaSource = ''
if ($env:JAVA_HOME -and (Test-Path (Join-Path $env:JAVA_HOME 'bin\java.exe'))) {
    $java = Join-Path $env:JAVA_HOME 'bin\java.exe'
    $javaSource = 'JAVA_HOME'
} else {
    $java = Find-Exe 'java'
    $javaSource = 'PATH'
}
if (-not $java) {
    Add-Result 'Java >= 17' 'FAIL' 'No java via JAVA_HOME or PATH (set JAVA_HOME to Android Studio''s jbr folder).'
} else {
    $v = Get-VersionFrom (Invoke-Tool $java @('-version')) 'version "(\d+(?:\.\d+)?)'
    if ($v -and $v.Major -ge 17) {
        Add-Result 'Java >= 17' 'PASS' "$v via $javaSource ($java)"
    } else {
        Add-Result 'Java >= 17' 'FAIL' "found version '$v' via $javaSource ($java)"
    }
}
if (-not $env:JAVA_HOME) {
    Add-Result 'JAVA_HOME set' 'WARN' 'Not set. Command-line Gradle builds should use Android Studio''s JBR (docs/setup.md, step 4).' $false
} else {
    Add-Result 'JAVA_HOME set' 'PASS' $env:JAVA_HOME $false
}

# --- 8. Android SDK ---------------------------------------------------------------------------
$sdk = $env:ANDROID_HOME
if (-not $sdk -or -not (Test-Path $sdk)) {
    $why = if ($sdk) { "ANDROID_HOME=$sdk does not exist" } else { 'ANDROID_HOME not set' }
    Add-Result 'ANDROID_HOME' 'FAIL' "$why (docs/setup.md, steps 3-4)."
    Add-Result 'SDK platform-tools (adb)' 'FAIL' 'Needs ANDROID_HOME.'
    Add-Result 'SDK platforms;android-37' 'FAIL' 'Needs ANDROID_HOME.'
} else {
    Add-Result 'ANDROID_HOME' 'PASS' $sdk

    $sdkAdb = Join-Path $sdk 'platform-tools\adb.exe'
    if (Test-Path $sdkAdb) {
        $sdkAdbVer = Get-VersionFrom (Invoke-Tool $sdkAdb @('version')) 'Version (\d+\.\d+\.\d+)'
        Add-Result 'SDK platform-tools (adb)' 'PASS' "adb $sdkAdbVer at $sdkAdb"

        $pathAdb = Find-Exe 'adb'
        if ($pathAdb -and ($pathAdb -ne $sdkAdb)) {
            $pathAdbVer = Get-VersionFrom (Invoke-Tool $pathAdb @('version')) 'Version (\d+\.\d+\.\d+)'
            if ($pathAdbVer -ne $sdkAdbVer) {
                Add-Result 'adb on PATH matches SDK' 'WARN' "PATH has adb $pathAdbVer at $pathAdb; SDK has $sdkAdbVer. Mismatched adb versions restart each other's server." $false
            } else {
                Add-Result 'adb on PATH matches SDK' 'PASS' "$pathAdb (same version)" $false
            }
        }
    } else {
        Add-Result 'SDK platform-tools (adb)' 'FAIL' "$sdkAdb not found (SDK Manager > SDK Tools > Platform-Tools)."
    }

    $platforms = Join-Path $sdk 'platforms'
    $p37 = $null
    if (Test-Path $platforms) {
        $p37 = Get-ChildItem $platforms -Directory -ErrorAction SilentlyContinue |
            Where-Object { $_.Name -match '^android-37(\.\d+)?$' } | Select-Object -First 1
    }
    if ($p37) {
        Add-Result 'SDK platforms;android-37' 'PASS' $p37.FullName
    } else {
        Add-Result 'SDK platforms;android-37' 'FAIL' 'Not installed (SDK Manager > SDK Platforms > Android 17, API 37).'
    }
}

# --- 9. GitHub CLI (optional) -----------------------------------------------------------------
$gh = Find-Exe 'gh'
if ($gh) {
    Add-Result 'gh (optional)' 'PASS' (Get-FirstLine (Invoke-Tool $gh @('--version'))) $false
} else {
    Add-Result 'gh (optional)' 'SKIP' 'Not installed (optional).' $false
}

# --- Report -----------------------------------------------------------------------------------
$script:Results | Format-Table -AutoSize -Wrap Check, Status, Detail | Out-String -Width 220 | Write-Output

$failed = @($script:Results | Where-Object { $_.Required -and $_.Status -eq 'FAIL' })
if ($failed.Count -gt 0) {
    Write-Output ("{0} required check(s) failed: {1}" -f $failed.Count, (($failed | ForEach-Object { $_.Check }) -join '; '))
    exit 1
}
Write-Output 'All required checks passed.'
exit 0
