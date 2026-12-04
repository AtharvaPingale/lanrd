# Setting up the build environment

This installs everything needed to build lanrd. Installing software needs administrator rights. When you're done, run `tools\check_env.ps1` (step 6) and fix anything it reports as FAIL.

## 1. Visual Studio C++ components
Visual Studio 2022 or 2026 works. The commands below assume Visual Studio Community 2026 at its default location, `C:\Program Files\Microsoft Visual Studio\18\Community`.

1. Open **Visual Studio Installer** and click **Modify** next to your Visual Studio.
2. Under **Workloads**, tick **Desktop development with C++**.
3. Under **Installation details** on the right, make sure these are ticked:
   - MSVC C++ x64/x86 build tools (latest)
   - Windows 11 SDK (latest)
   - **C++ CMake tools for Windows** (provides CMake and Ninja)
   - **C++ AddressSanitizer** (needed for the `windows-asan` and `windows-fuzz` presets)
   - **vcpkg package manager**
4. Click **Modify** and wait for it to finish.

Command-line alternative, in an administrator PowerShell:

```powershell
& "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\setup.exe" modify `
  --installPath "C:\Program Files\Microsoft Visual Studio\18\Community" `
  --add Microsoft.VisualStudio.Workload.NativeDesktop `
  --add Microsoft.VisualStudio.Component.VC.CMake.Project `
  --add Microsoft.VisualStudio.Component.VC.ASAN `
  --add Microsoft.VisualStudio.Component.Vcpkg `
  --passive
```

### Allowing PowerShell scripts
Windows PowerShell blocks scripts by default ("running scripts is disabled on this system"). Once, in a normal PowerShell (no administrator rights needed), run:

```powershell
Set-ExecutionPolicy -Scope CurrentUser -ExecutionPolicy RemoteSigned
```

`RemoteSigned` runs local scripts such as `tools\check_env.ps1`, and requires downloaded scripts to be signed. `Launch-VsDevShell.ps1` is signed by Microsoft.

### Opening an x64 Developer PowerShell
`cl`, CMake, Ninja and the bundled vcpkg are only on `PATH` inside a Developer shell. The Start-menu shortcut "Developer PowerShell for VS" targets **x86** by default, but lanrd needs **x64**. In any PowerShell window, run:

```powershell
& "C:\Program Files\Microsoft Visual Studio\18\Community\Common7\Tools\Launch-VsDevShell.ps1" -Arch amd64 -HostArch amd64 -SkipAutomaticLocation
```

For Visual Studio 2022, replace `18` with `2022` in the path.

## 2. FFmpeg (gyan.dev full build)
```powershell
winget install --id Gyan.FFmpeg -e
```
Open a new terminal afterwards so that `ffmpeg` and `ffprobe` are on `PATH`. FFmpeg 7.0 or newer is required, with the `ddagrab` filter and at least one of `h264_nvenc`, `h264_amf`, `h264_qsv` or `libx264`.

## 3. Android Studio and SDK
```powershell
winget install --id Google.AndroidStudio -e
```
1. Start Android Studio and finish the setup wizard (Standard install).
2. Open **More Actions → SDK Manager**.
3. Under **SDK Platforms**, tick **Android 17 (API 37)**.
4. Under **SDK Tools**, tick **Android SDK Build-Tools** (latest), **Android SDK Platform-Tools**, and **Android SDK Command-line Tools (latest)**.
5. Click **Apply**.

## 4. Environment variables
Run this in a normal (non-administrator) PowerShell. The values are the default install locations; adjust them if yours differ.

```powershell
[Environment]::SetEnvironmentVariable('ANDROID_HOME', "$env:LOCALAPPDATA\Android\Sdk", 'User')
[Environment]::SetEnvironmentVariable('JAVA_HOME', 'C:\Program Files\Android\Android Studio\jbr', 'User')
```

Android Studio's bundled JBR provides JDK 17 or newer. Close and reopen your terminals so they pick up the new variables.

**About `adb`:** you may also have a standalone `adb` on `PATH`. If its version differs from the SDK's copy, the two can fight over the adb server ("adb server version doesn't match"). Either remove that folder from `PATH`, or put `%ANDROID_HOME%\platform-tools` before it. `check_env.ps1` warns if they differ.

## 5. Optional: GitHub CLI
```powershell
winget install --id GitHub.cli -e
```

## 6. Check the environment
In an **x64 Developer PowerShell** (step 1), from the repository root:

```powershell
.\tools\check_env.ps1
```

It prints a PASS/FAIL table and exits with code 1 if anything required is missing.

## 7. Fuzzing
The fuzzers build only with the `windows-fuzz` preset. In an **x64 Developer PowerShell**, from the repository root:

```powershell
cd host
cmake --preset windows-fuzz
cmake --build --preset windows-fuzz
cd ..
.\tools\run_fuzzers.ps1                              # every fuzzer, 120 s each
.\tools\run_fuzzers.ps1 -Seconds 10 -Name fuzz_udp   # a quick run of one
```

Corpora are kept in `host\out\fuzz\<name>\corpus`, so each run starts from what earlier runs found. Crash inputs go to `host\out\fuzz\<name>\artifacts`. To reproduce one, run the fuzzer with the file as its only argument.

## 8. End-to-end tests (loopback)
The E2E tests run the real host with FFmpeg and `lanrd-test-client` on this PC, so they need the GPU encoder and an unlocked desktop; CI never runs them. Build the release preset, then in an **x64 Developer PowerShell**:

```powershell
cd host
ctest --preset windows-release-e2e                   # all scenarios, about 3 minutes
ctest --preset windows-release-e2e -R e2e.restart    # one scenario
```

Each test runs `tools\run_e2e.ps1`, which uses its own data directory, `tests\e2e\data` (git-ignored), so your real pairing is never touched. On first use it writes a `config.json` with `allow_loopback` and ports 19002/19001/15004 (so it doesn't collide with a running host on the default ports), pairs the test client with `lanrd-host pair --yes --ip 127.0.0.1` (`--yes` stands in for the person who would approve the phone; the client keeps its credentials in `device.txt`), and runs `probe`. Outputs and logs for each scenario are kept in `tests\e2e\data\out`.

To run one scenario for longer:

```powershell
tools\run_e2e.ps1 -Scenario clean -Seconds 60 `
    -HostExe host\out\build\windows-release\lanrd-host.exe `
    -ClientExe host\out\build\windows-release\tools\test_client\lanrd-test-client.exe
```

Delete `tests\e2e\data` to start over (for example after changing GPUs, so `probe` runs again).

## 9. Firewall rules (for the phone)
The phone connects to the PC on TCP `control_port` (9002) and sends INPUT and NACK datagrams to UDP `input_port` (9001). In an **administrator** PowerShell, from the repository root:

```powershell
tools\firewall.ps1            # add or update the two inbound rules (Private networks only)
tools\firewall.ps1 -Remove    # remove them
tools\firewall.ps1 -DryRun    # show what it would do; needs no elevation
```

The rules only apply while your network's profile is **Private** (Settings > Network & internet > your Wi-Fi or Ethernet network > Network profile type). The ports come from `%APPDATA%\lanrd\config.json`; after changing a port there, run the script again.
