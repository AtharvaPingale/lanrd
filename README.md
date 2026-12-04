# lanrd

Low-latency remote desktop from a Windows PC to an Android phone on the same Wi-Fi network. The PC's screen is captured and hardware-encoded as H.264, sent over encrypted UDP with NACK-based loss recovery, and shown on the phone; touch and keyboard input travel back.

- **Host** (Windows, C++20): captures with FFmpeg (`ddagrab`), encodes with NVENC, AMF, QSV or x264, packetizes and encrypts the video, and injects mouse and keyboard input.
- **Client** (Android, Kotlin): reassembles frames, decodes with MediaCodec straight into a SurfaceView, and sends touch gestures and keyboard input.
- **Scope:** one PC monitor, one phone, a private LAN. See [Limitations](#limitations).

## Status

The MVP is implemented and tested on one PC and one phone (see [docs/hardware.md](docs/hardware.md)). **Glass-to-glass latency has not been measured**, so the ≤ 40 ms target is unverified; the stage timings the app does measure are below.

## Architecture

```mermaid
flowchart LR
  subgraph Host["Host (Windows, C++20)"]
    FF["FFmpeg<br/>ddagrab, H.264"] -- "RTP over 127.0.0.1" --> RX["rtp-rx<br/>depacketize (marker bit)"]
    RX --> VS["VideoSender<br/>AEAD seal, 1200-byte datagrams"]
    VS --> RING[("RetransmitRing<br/>32 frames")]
    SC["StreamController<br/>one thread, events and timers"] -. "start, stop, restart" .-> FF
    SW["SystemWatcher<br/>lock, UAC, display change"] --> SC
    INJ["InputInjector"]
  end
  subgraph Client["Client (Android, Kotlin)"]
    VRX["video-rx<br/>FrameAssembler, NACKs"] --> DEC["MediaCodec"] --> SURF["SurfaceView"]
    TOUCH["touch, keyboard"]
  end
  VS == "UDP 9001: video and retransmissions" ==> VRX
  VRX -- "UDP: NACK" --> RING
  TOUCH -- "UDP: INPUT" --> INJ
  Host <-- "TCP 9002: handshake and control (sealed)" --> Client
```

Video goes out of one UDP socket and NACKs and input come back to it. A TCP control connection carries the handshake, stream configuration, keepalives and clicks. The wire format is in [protocol/PROTOCOL.md](protocol/PROTOCOL.md).

## Measured results

Setup: a PC with an NVIDIA GPU and a recent Android phone, both on 5 GHz Wi-Fi through the same router; 3440×1440 at 60 fps, 20 Mbps, NVENC with intra refresh ([docs/hardware.md](docs/hardware.md)).

### Latency

| Stage | Result | How it was obtained |
|---|---|---|
| Network (first packet sent to frame complete on the phone) | p50 7 to 12 ms | **Measured** by the stats overlay, 30 s session |
| Decode (frame queued to rendered) | p50 6 to 8 ms | **Measured** by the stats overlay, same session |
| Capture + encode + display | not available | Would be **derived** as glass-to-glass − network − decode |
| **Glass-to-glass** | **not measured** | The slow-motion camera measurement was skipped |

[tools/latency_timer.html](tools/latency_timer.html) is the page for that measurement: open it fullscreen on the PC, stream it, and film the monitor and phone together at 240 fps. Results would go in [docs/latency.md](docs/latency.md).

### Loss recovery

| Test | Packet loss | NACK | Unrecovered frames |
|---|---|---|---|
| Loopback, random loss | 1% | on | 0 of about 585 |
| Loopback, bursts of 4 | 5% | on | 0 of about 585 |
| Loopback, whole frames dropped | 1% of frames | on | 1 (0.17%), all 7 drops detected |
| **Loopback, baseline** | 1% | **off** | **167 (29.3%)** |
| Real Wi-Fi, no added loss | natural | on | 1 of 1707 (0.06%); 98% of lost packets recovered |
| Real Wi-Fi, 1% added outbound loss | 1% extra | on | 6 of about 14,500 (0.04%) |

At about 35 packets per frame, 1% packet loss hits roughly 30% of frames, so without NACK about a third of the picture would be damaged. Details of the loopback runs are in [docs/latency.md](docs/latency.md). The 1% Wi-Fi run used [clumsy](https://jagt.github.io/clumsy/) for about 11 minutes, with a lock, a UAC prompt, a resolution change and a Wi-Fi drop during it; every one of those recovered automatically, on the same encoder.

## Design decisions

- **UDP for video, TCP for control.** A late video packet is worth nothing, so video is not retransmitted by the network stack; the app recovers only what it can still use in time. Clicks go over TCP and carry their own position, so they cannot overtake the mouse move before them.
- **NACK with identical resends, plus whole-frame recovery.** The client asks for exactly the packets it is missing. The host resends the original ciphertext, so no new (key, counter) pair is spent, and limits resends per packet and total bytes so NACKs cannot be used to amplify traffic. Small P-frames fit in one or two packets and can vanish without a trace, so the client also notices gaps in `frame_id` and asks for the whole frame.
- **Intra refresh instead of keyframes.** NVENC spreads the intra-coded blocks over a few dozen frames, so there are no periodic bitrate spikes. A damaged picture heals within the refresh period, and a stuck stream is fixed by restarting the encoder.
- **Stream epochs with START gating.** Every encoder start is a numbered epoch announced in `STREAM_CONFIG` with its first frame id. The host launches FFmpeg only after the client answers START for that epoch, so stale packets from an older epoch are never mixed into a new one.
- **The RTP marker bit marks the end of a frame.** Raw H.264 over a pipe only reveals a frame's end when the next one begins, which costs a whole frame of latency. FFmpeg therefore sends RTP to localhost, and the host sends a frame the moment its marker-bit packet arrives.
- **One controller for every stream decision.** Session changes, START, lock and unlock, display changes, FFmpeg exits and capture-probe results are all events on one thread, driven by a fake clock in tests. A lock, a UAC prompt or a resolution change is told apart from a real encoder failure, so only real encoder failures count toward falling back to another encoder.
- **AEAD with transcript binding and commit-after-auth replay windows.** See the next section.

## Security model

- **Pairing.** `lanrd-host pair` shows a QR code that holds a one-time token, not a secret. The phone scans it and the two do an ephemeral P-256 key exchange (the phone commits to its key before it sees the PC's). **The person at the PC then has to approve the phone** (`y/N`, with the phone's name). Only then does the host create a secret for that phone alone, save it and send it, encrypted. The QR code works once, so a photo of it is useless on its own: whoever used it would need your approval, and your own scan would fail, which you would notice. The host keeps every phone's secret under Windows DPAPI, and each phone keeps its own under the Android Keystore.
- **Handshake.** The phone says which paired phone it is (a device id), and both sides prove knowledge of that phone's secret with HMACs over the whole handshake transcript, and every session key is derived from the secret, both nonces and that transcript, so tampering with any handshake byte breaks the keys. Proof checks are constant-time.
- **After pairing, everything is AES-128-GCM.** Control messages, video, NACKs and input each have their own key, a counter owned by one thread, and a replay window. A window is checked before decryption without side effects and updated only after authentication succeeds, so a forged packet cannot move it.
- **Input is injected only** after authentication, only for the active session, and only from the paired phone's IP. Stuck keys and buttons are released when a session ends.
- **Network exposure.** The sockets accept only private source addresses (loopback only when explicitly allowed). Five failed handshakes from an address ban it for a minute. Every parser is bounds-checked and fuzzed with libFuzzer.
- **Limits.** There is no forward secrecy: someone who records traffic and later steals the pairing secret can decrypt that traffic. Anyone who holds a paired phone's secret can control the PC, so a lost or stolen phone should be removed (for now by deleting `devices.bin`, which forgets every phone). Someone sitting at the PC can approve a pairing themselves. The video of a stream is not hidden from someone with access to the PC itself.

## Build and run

You need Windows 10 or 11, Visual Studio with the C++ workload, FFmpeg 7 or newer with `ddagrab`, and Android Studio with SDK platform 37. [docs/setup.md](docs/setup.md) has the exact steps, and `tools\check_env.ps1` checks them.

**Host.** In an x64 Visual Studio Developer PowerShell:

```powershell
cd host
cmake --preset windows-release
cmake --build --preset windows-release
ctest --preset windows-release
```

The program is `host\out\build\windows-release\lanrd-host.exe`. Presets `windows-debug`, `windows-asan` and `windows-fuzz` exist too.

**Android.**

```powershell
cd android
.\gradlew.bat assembleDebug testDebugUnitTest
```

Install `android\app\build\outputs\apk\debug\app-debug.apk` on the phone (`adb install -r`).

**First run.**

1. `lanrd-host probe` tests screen capture and each encoder and writes `probe.json` to `%APPDATA%\lanrd`.
2. In an administrator PowerShell, `tools\firewall.ps1` opens TCP 9002 and UDP 9001 on the Private network profile.
3. Stop `lanrd-host run` if it is running (pairing uses the same port), then run `lanrd-host pair`. It prints a QR code. In the app, tap **Scan QR**. The PC window asks you to approve the phone; answer `y` there. Pairing a second phone is the same.
4. `lanrd-host run` starts the host. Open the app and tap **Connect**. If the PC runs a VPN, disconnect it or allow LAN traffic.

Settings are in `%APPDATA%\lanrd\config.json` (created on first run): `encoder` (`auto`, `nvenc`, `amf`, `qsv` or `x264`), `fps`, `bitrate_kbps`, `ffmpeg_path` and the ports. On the phone: tap to click, long-press to right-click, double-tap and drag to drag, two fingers to scroll, a three-finger tap for the stats overlay, and **pinch to zoom** (up to 4x; drag with two fingers to move around while zoomed, double-tap with two fingers to fit the screen again). The **Menu** button at the top right opens the keyboard, key strip, stats and disconnect controls.

**Tests.** The host has about 320 unit tests and the app about 190. Cross-language test vectors in `protocol/test-vectors` are produced by the C++ code and checked by both languages. `ctest --preset windows-release-e2e` runs the loopback end-to-end scenarios (they need a GPU and a desktop, so CI skips them), and `tools\run_fuzzers.ps1` runs the fuzzers. GitHub Actions builds both sides and runs the release and ASan host tests and the app's tests.

## Limitations

- One monitor, one phone, one stream at a time. No audio, clipboard or file transfer.
- Local network only; there is no internet access or NAT traversal. The phone needs the local network permission on Android 17.
- The lock screen and UAC prompts are not streamed (they are not capturable without running as a service). The phone shows "Host screen unavailable" and the stream returns on its own afterwards. Ctrl+Alt+Del cannot be sent.
- H.264 only, SDR only. US keyboard layout for punctuation keys.
- Tested on one PC and one phone. Dual-interface hosts (Ethernet and Wi-Fi together), 150% and 200% display scaling and a 30-minute soak were not tested; the longest soak was about 11 minutes.
- The latency target has not been verified (see [Status](#status)).
- Released under the [MIT licence](LICENSE).

## Roadmap

Ideas that the current design leaves room for, in rough order of value:

1. Native capture and encode (no FFmpeg process or RTP hop): on-demand keyframes, GPU downscaling to the phone's resolution.
2. Measure glass-to-glass latency, then tune intra-refresh length, bitrate and pacing one variable at a time.
3. Forward secrecy with an ephemeral key exchange in the handshake (the pairing exchange already has one), and a command to remove one paired phone.
4. Forward error correction alongside NACK, and adaptive bitrate.
5. Audio, a trackpad mode, monitor switching and clipboard sync.
6. HEVC or AV1 when the phone decodes them in hardware.
7. Running as a service, to capture the lock screen and UAC prompts.

## Documents

- [protocol/PROTOCOL.md](protocol/PROTOCOL.md): the wire format.
- [docs/setup.md](docs/setup.md): installing the build tools.
- [docs/hardware.md](docs/hardware.md): the hardware used for testing.
- [docs/latency.md](docs/latency.md): measurements.
