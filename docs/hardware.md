# Test hardware (2026-11-27)

The kind of setup lanrd is developed and measured on. Resolution, decoder choice and latency tuning are based on it.

## Host PC
| | |
|---|---|
| GPU | Discrete NVIDIA GPU (NVENC) |
| Monitor | 3440×1440 at about 60 Hz |
| Network | **5 GHz** Wi-Fi, no Ethernet. Windows network profile: Private. |
| VPN | A VPN client, if one is running, must be disconnected or set to allow LAN traffic while streaming. |
| FFmpeg | 9.1 full build (gyan.dev) |

### `lanrd-host probe`
| Profile | Intra-refresh | GOP | Note |
|---|---|---|---|
| nvenc | OK | OK | `auto` choice |
| amf | FAIL | FAIL | no AMD GPU |
| qsv | FAIL | FAIL | no Intel GPU |
| x264 | OK | OK | software fallback |

## Phone
| | |
|---|---|
| Model | A recent high-end Android phone |
| OS | Android 17 (API 37) |
| Network | **5 GHz** Wi-Fi, same router as the PC |

### H.264 decoders
| Decoder | FEATURE_LowLatency | 1080p60 | 1440p60 | 3440×1440@60 |
|---|---|---|---|---|
| Vendor hardware decoder, low-latency variant (selected by §6.2.7) | **yes** | yes | yes | **yes** |
| Vendor hardware decoder | no | yes | yes | yes |
| Android software decoder | no | yes | yes | yes |

## Consequences
- **Resolution:** the phone decodes 3440×1440 at 60 fps in hardware, so the Phase 0 exit criterion holds.
- **Network:** both devices are on 5 GHz Wi-Fi, so every video packet crosses the air twice (PC → router → phone). Expect more latency and loss than with a wired PC.
- **Decoder:** watch rendered fps at high resolutions with a vendor low-latency decoder (pitfall 29), and fall back to the plain hardware decoder with `KEY_LOW_LATENCY` if it can't keep up.
