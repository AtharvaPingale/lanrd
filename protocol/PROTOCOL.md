# lanrd wire protocol, version 2

This is the normative description of what goes over the network between `lanrd-host` (Windows) and the lanrd Android client. Any wire-format change must update this file, the C++ code (`common/`), the Kotlin code, and the test vectors in `protocol/test-vectors/` in the same commit.

This file covers only what each side sends and accepts, not host-internal behavior (threads, encoder restarts, retransmission buffering).

## 1. Conventions
- All multi-byte integers are **little-endian**, unless stated otherwise. (RTP between FFmpeg and the host is big-endian, but it never leaves the host.)
- `u8`/`u16`/`u32`/`u64` are unsigned; `i16` is two's-complement signed.
- Strings are UTF-8 with an explicit length prefix and no terminator.
- Host clock: QPC-based monotonic microseconds. Client clock: `SystemClock.elapsedRealtimeNanos() / 1000`.
- `frame_id` and 32-bit timestamps use serial arithmetic: `a` is newer than `b` if `(int32)(a − b) > 0`. Exactly half the range apart (`a − b = 2³¹`) is **not** newer.
- `‖` means concatenation.

## 2. Constants
| Constant | Value |
|---|---|
| `PROTOCOL_VERSION` | 2 |
| `HOST_CONTROL_PORT` | 9002 (TCP) |
| `HOST_INPUT_PORT` | 9001 (UDP; receives INPUT and NACK, sends video and retransmissions) |
| `CLIENT_VIDEO_PORT` | 9000 (UDP, default; the client reports its actual port in HELLO) |
| `VIDEO_CHUNK` | 1200 bytes |
| `GCM_TAG` | 16 bytes |
| `MAX_FRAME_BYTES` | 4 MiB (4,194,304) |
| `MAX_PACKETS_PER_FRAME` | 3496 (= ⌈MAX_FRAME_BYTES / VIDEO_CHUNK⌉) |
| `MAX_CONTROL_FRAME` | 65,536 bytes |
| `MIN_SEALED_CONTROL` | 17 bytes (1-byte type + 16-byte tag) |
| `MAX_TEXT` | 1024 bytes |
| `MAX_NACK_RANGES` | 32 |
| `PING_INTERVAL` | 1000 ms |
| `SESSION_TIMEOUT` | 3000 ms with no control message |
| `HANDSHAKE_TIMEOUT` | 5000 ms |
| `START_TIMEOUT` | 3000 ms (host waiting for `START(epoch)`) |
| `REPLAY_WINDOW` | 8192 |
| `RESTART_MIN_INTERVAL` | 2000 ms |
| `RESTART_RESEND` | 2000 ms |
| `PAIR_TOKEN_LIFETIME` | 300 s (a pairing QR code stops working) |
| `PAIR_STEP_TIMEOUT` | 10 s (each step of the pairing exchange before the user is asked) |
| `PAIR_APPROVAL_TIMEOUT` | 60 s (how long the user has to approve) |

NACK timing constants (`NACK_HOLDOFF`, `TAIL_TIMEOUT`, `NACK_RETRY`, `FRAME_GIVEUP`, `KEYFRAME_GIVEUP`) govern client behavior and are defined with the other constants in `common/`.

## 3. Handshake and keys
`S` is the 32-byte secret of **one paired phone** (section 7: every phone gets its own, and the host keeps a list). `Nc` (client) and `Nh` (host) are 16-byte random nonces from a CSPRNG. Labels are ASCII, no terminator. The key labels still say `v1`: they name the key schedule, which did not change in version 2.

```
T            = SHA-256( HELLO_msg ‖ HELLO_ACK_core )
               HELLO_msg      = the encoded HELLO message (type byte + fields, no length prefix)
               HELLO_ACK_core = 0x02 ‖ version (u16) ‖ Nh   (HELLO_ACK without host_proof)
host_proof   = HMAC-SHA256(S, "lanrd-v1-host"   ‖ T)
client_proof = HMAC-SHA256(S, "lanrd-v1-client" ‖ T)
key(label)   = HKDF-SHA256(IKM = S, salt = T, info = label, L = 16)
```

| Key | Label | `channel_id` | Protects |
|---|---|---|---|
| `K_ctrl_c2h` | `lanrd-v1-ctrl-c2h` | 1 | Control, client → host |
| `K_ctrl_h2c` | `lanrd-v1-ctrl-h2c` | 2 | Control, host → client |
| `K_video` | `lanrd-v1-video-h2c` | 3 | Video packets |
| `K_input` | `lanrd-v1-input-c2h` | 4 | UDP INPUT packets |
| `K_nack` | `lanrd-v1-nack-c2h` | 5 | UDP NACK packets |

**AEAD:** AES-128-GCM, 16-byte tag. The 12-byte nonce is `channel_id (u32) ‖ counter (u64)`. Each key's counter starts at 0 in every session and increments once per sealed message; a (key, counter) pair is never used for two different plaintexts. A video retransmission resends the original datagram byte for byte.

**No forward secrecy:** whoever obtains `S` can decrypt recorded sessions.

**Sequence:**
1. Client connects (TCP) and sends HELLO, unsealed. HELLO carries the phone's `device_id`.
2. Host checks the version (mismatch: ERROR `VERSION_MISMATCH`, then close) and looks up `S` for `device_id`. An unknown id is treated like a wrong proof: the host closes without an answer and the attempt counts against the source address. Otherwise it generates `Nh`, computes `T`, and sends HELLO_ACK.
3. Client computes `T` and checks `host_proof` in constant time. On mismatch it closes ("Host not recognized, re-pair").
4. Client sends AUTH. Host checks `client_proof` in constant time; on mismatch it closes without an error message.
5. Both derive the five keys. From here on, every control frame in both directions is sealed. The host's first sealed message is STREAM_CONFIG.

The whole handshake must finish within `HANDSHAKE_TIMEOUT`.

## 4. Control channel (TCP)
### 4.1 Framing
```
frame = len (u32) ‖ body          1 ≤ len ≤ MAX_CONTROL_FRAME
```
- **Before auth:** `body` is a message (§4.2).
- **After auth:** `body` is `ciphertext ‖ tag`, sealed with the sender's control key; `len ≥ MIN_SEALED_CONTROL`. The counter is implicit (each side counts frames per direction), and the AAD is the 4-byte `len` prefix.

### 4.2 Messages
A message is `type (u8) ‖ fields`. Sizes include the type byte.

| Type | Name | Dir | Fields | Size |
|---|---|---|---|---|
| 0x01 | HELLO | C→H | u16 version, u8[16] Nc, u8[8] device_id, u16 video_port, u16 client_screen_w, u16 client_screen_h, u8 name_len, u8[name_len] device_name | 34 + name_len |
| 0x02 | HELLO_ACK | H→C | u16 version, u8[16] Nh, u8[32] host_proof | 51 |
| 0x03 | AUTH | C→H | u8[32] client_proof | 33 |
| 0x04 | PAIR_REQUEST | C→H | u16 version, u8[32] commit, u8[32] token_proof, u8 name_len, u8[name_len] device_name | 68 + name_len |
| 0x05 | PAIR_HOST_KEY | H→C | u8[65] host_key, u8[32] host_proof | 98 |
| 0x06 | PAIR_REVEAL | C→H | u8[65] client_key, u8[16] nc | 82 |
| 0x07 | PAIR_RESULT | H→C | u8 status (0 denied, 1 approved); if approved also u8[8] device_id, u16 control_port, u8[48] sealed_secret | 2 (denied) or 60 (approved) |
| 0x10 | STREAM_CONFIG | H→C | u8 epoch, u32 first_frame_id, u16 width, u16 height, u8 fps, u32 bitrate_kbps, u8 codec (1 = H.264), u16 input_port | 18 |
| 0x11 | START | C→H | u8 epoch | 2 |
| 0x12 | STOP | C→H | — | 1 |
| 0x13 | PING | C→H | u32 ping_id, u64 client_ts_us | 13 |
| 0x14 | PONG | H→C | u32 ping_id, u64 client_ts_us (echoed), u64 host_ts_us | 21 |
| 0x15 | RESTART_ENCODER | C→H | u8 epoch (the epoch to replace) | 2 |
| 0x16 | CLIENT_STATS | C→H | u32 frames_rendered, u32 frames_unrecovered, u32 packets_lost, u32 packets_recovered, u16 decode_p50, u16 net_p50 (both in 0.1 ms) | 21 |
| 0x20 | MOUSE_BUTTON | C→H | u8 button (1 left, 2 right, 3 middle), u8 down (0/1), u16 x, u16 y (normalized as MOUSE_ABS) | 7 |
| 0x21 | KEY | C→H | u16 vk, u16 scan (0 = derive), u8 flags (bit0 down, bit1 extended) | 6 |
| 0x22 | TEXT | C→H | u16 len (≤ 1024), u8[len] UTF-8 | 3 + len |
| 0x23 | RELEASE_ALL | C→H | — | 1 |
| 0x30 | ERROR | H→C | u16 code, u8 len, u8[len] UTF-8 message | 4 + len |

**Error codes:** 1 `VERSION_MISMATCH`, 2 `BUSY` (too many pending handshakes), 3 `ENCODER_FAILED`, 4 `CAPTURE_LOST` (host screen unavailable), 5 `INTERNAL`. ERROR is unsealed before auth and sealed after.

### 4.3 Decoder rules
- A message whose body isn't exactly the size its type requires is **malformed**. That includes a HELLO, TEXT or ERROR whose length field doesn't match the bytes that follow, and a TEXT `len` above 1024. A malformed message, or a sealed frame shorter than `MIN_SEALED_CONTROL`, closes the session.
- An **unknown type** is ignored after auth (forward compatibility). The pairing messages (0x04–0x07) are valid only on a pairing connection (section 7); on a session connection they are a protocol error.
- The decoder doesn't check field values (for example `button`, `down`, `codec`, or whether a string is valid UTF-8). The session logic does.
- Encoders refuse a device name or ERROR message over 255 bytes, or a TEXT over 1024 bytes. A longer text must be split into several TEXT messages.

## 5. Video packet (UDP, host → client)
Sent from `host:input_port` to `client:video_port`.

```
off  size  field
0    1     version = 1
1    1     kind = 0x01 (VIDEO)
2    1     flags: bit0 KEYFRAME (the access unit contains an IDR), bit1 LAST (last packet of the frame)
3    1     epoch (u8), from STREAM_CONFIG
4    8     seq (u64): K_video counter, also the nonce counter
12   4     frame_id (u32)
16   2     packet_index (u16)
18   2     packet_count (u16)
20   4     host_send_ts_us (u32): low 32 bits of host µs, taken once before sending packet 0
24   N     ciphertext, 1 ≤ N ≤ 1200
24+N 16    GCM tag
AAD = bytes 0–23
```

- The plaintext of packet `i` is bytes `[i × 1200, min((i + 1) × 1200, len))` of the Annex-B access unit.
- `frame_id` starts at 0 in each session and isn't reset when the encoder restarts. Every access unit the host finalizes while streaming consumes one, including those it had to discard, so the client sees discarded frames as gaps. STREAM_CONFIG announces each epoch's first frame_id.
- A retransmission is the original datagram, unchanged, with the same `seq`.

**Receiver rules** (anything else is dropped silently):
- 41 ≤ datagram size ≤ 1240; version 1; kind 0x01.
- 1 ≤ `packet_count` ≤ 3496 and `packet_index` < `packet_count`.
- LAST is set exactly when `packet_index == packet_count − 1`.
- Every packet except the last carries exactly 1200 ciphertext bytes.
- Flag bits 2–7 are ignored.
- Order: `replay.check(seq)` (no side effects) → AEAD open → `replay.commit(seq)` only if the open succeeded. A packet that fails authentication never changes the replay window.

**Replay window** (both sides must implement exactly this; one window per key):
- Before anything is committed, every `seq` is accepted, including 0.
- Let `top` be the largest committed `seq`. A `seq > top` is accepted.
- A `seq` with `top − seq ≥ REPLAY_WINDOW` (8192) is rejected as too old.
- Otherwise it is accepted only if it hasn't been committed before.
- Committing a `seq` above `top` slides the window: `seq` becomes `top`, and seqs that fall out of the window are forgotten. A jump of 8192 or more forgets everything older.

## 6. Client → host UDP packets
Sent from the client to `host:input_port`.

```
off  size  field
0    1     version = 1
1    1     kind: 0x02 INPUT (sealed with K_input), 0x03 NACK (sealed with K_nack)
2    2     reserved = 0
4    8     seq (u64): counter of the key used
12   N     ciphertext
12+N 16    GCM tag
AAD = bytes 0–11
```

**Receiver rules:** version 1; kind 0x02 or 0x03; reserved exactly 0; for INPUT, N = 5; for NACK, 10 ≤ N ≤ 134. The host keeps one replay window per key and uses the same check → open → commit order as §5.

### 6.1 INPUT plaintext
`type (u8) ‖ fields`, always 5 bytes.

| Type | Name | Fields | Meaning |
|---|---|---|---|
| 0x01 | MOUSE_ABS | u16 x, u16 y | Normalized over the captured monitor: 0 = left/top edge, 65535 = right/bottom edge |
| 0x02 | — | — | Reserved for MOUSE_REL (post-MVP); ignored |
| 0x03 | SCROLL | i16 dx, i16 dy | Wheel units (120 = one notch); +dy = wheel forward (content moves down), +dx = scroll right |

Unknown types are ignored. The host applies MOUSE_ABS only if its `seq` is greater than the last applied MOUSE_ABS `seq`.

### 6.2 NACK plaintext
```
u8 epoch, u32 frame_id, u8 range_count (1–32), range_count × (u16 first_index, u16 count)
```
Size: 6 + 4 × range_count. A range with `count = 0` is invalid. The range `(0, 0xFFFF)` (`WHOLE_FRAME`) asks for every packet of a frame the client has received nothing of. The host clamps every range to the frame's real packet count, and ignores requests for frames it no longer has (or discarded).

## 7. Pairing

Pairing gives one phone its **own** device id and 32-byte secret `S`. The host keeps a list of paired phones, each with an independent secret. The QR code no longer holds a secret: it holds a one-time **token** that lets a phone *start* a pairing, and the pairing only completes if the person at the PC approves it. Someone who only photographs the QR code therefore gets nothing: they would have to be approved, and the token is spent by the first phone that reaches the approval step. The exchange also derives a six-digit code from the transcript; **neither side shows it in the current apps** (D-069), but it is part of the protocol and the test vectors, so showing it later needs no wire change.

### 7.1 The QR code (pairing URI)
```
lanrd://pair?h=<host IPv4>&p=<port>&id=<16 hex chars>&t=<base64url, no padding, 32-byte token>
```
`id` is the host id: 8 random bytes created once, shown on the phone to identify the host, and used by discovery (section 9). `t` is a fresh random token for this one pairing; it works for one pairing attempt that reaches the approval step, or `PAIR_TOKEN_LIFETIME`, whichever comes first. `p` is the port `lanrd-host pair` listens on, which is the control port.

Parsing rules (the same for every parser; `protocol/test-vectors/pairing_uri.json` lists valid and invalid examples):
- The URI starts with exactly `lanrd://pair?` (case-sensitive), followed by `&`-separated `key=value` parameters: `h`, `p`, `id` and `t`, each exactly once, in any order. Unknown, repeated or empty parameters, percent-encoding, a fragment and surrounding whitespace are all rejected.
- `h`: four decimal parts 0–255 separated by dots, without leading zeros (`0` itself is allowed).
- `p`: decimal 1–65535 without leading zeros or a sign.
- `id`: exactly 16 lowercase hex characters.
- `t`: base64url (RFC 4648 §5) without padding that decodes to exactly 32 bytes, with the unused low bits of the last character zero (43 characters).
- The host prints the parameters in the order `h`, `p`, `id`, `t`.

### 7.2 The exchange
`lanrd-host pair` listens on the control port (so `run` must be stopped) and shows the QR code. The phone connects, and the two sides exchange the four pairing messages of section 4.2, unsealed, in this order. `token` is the 32 bytes from the QR code; `name` is the phone's `device_name` as sent; labels are ASCII.

```
C: key pair (P-256, ephemeral), nc = 16 random bytes
   commit       = SHA-256("lanrd-v2-pair-commit" ‖ client_key ‖ nc)
   token_proof  = HMAC-SHA256(token, "lanrd-v2-pair-request" ‖ version (u16 LE) ‖ commit ‖ name)
C → H  PAIR_REQUEST(version, commit, token_proof, name)
H: checks version (mismatch: ERROR VERSION_MISMATCH, close) and token_proof (wrong: close, no answer)
   key pair (P-256, ephemeral)
   host_proof   = HMAC-SHA256(token, "lanrd-v2-pair-host" ‖ commit ‖ host_key)
H → C  PAIR_HOST_KEY(host_key, host_proof)
C: checks host_proof (wrong: "not the PC in the QR code", close)
C → H  PAIR_REVEAL(client_key, nc)
H: checks SHA-256("lanrd-v2-pair-commit" ‖ client_key ‖ nc) == commit, and that client_key is a valid point
both:
   T      = SHA-256("lanrd-v2-pair-transcript" ‖ commit ‖ host_key ‖ client_key ‖ nc)
   code   = the first 4 bytes of SHA-256("lanrd-v2-pair-code" ‖ T) as a big-endian u32, mod 1,000,000,
            as exactly six digits with leading zeros
   Z      = ECDH(own private key, peer key)           (the 32-byte x coordinate)
   K_pair = HKDF-SHA256(IKM = Z, salt = T, info = "lanrd-v2-pair-secret", L = 16)
the host asks the user at the PC (the apps do not show `code`); approved or not
H: if approved: device_id = 8 random bytes, S = 32 random bytes; the host SAVES them, then sends
   sealed_secret = AES-128-GCM(K_pair, nonce = 06 00 00 00 ‖ 0 (u64), aad = device_id ‖ control_port (u16 LE), S)
H → C  PAIR_RESULT(approved, device_id, control_port, sealed_secret)      (denied: PAIR_RESULT(0))
C: opens sealed_secret, keeps (host id, device_id, S, host address, control_port)
```

Why it is built this way:
- **`commit` before `host_key`.** The phone commits to its key before it sees the host's. A man in the middle therefore cannot pick a key after seeing the others in order to make both sides derive the same code; with only six digits that would otherwise take about a million tries. This matters only if the code is shown and compared.
- **The token proofs** show each side that the other saw the QR code, so a stranger on the network can neither start a pairing nor pose as the host. They do not protect against someone who saw the QR code. In the current apps the protection against that is the approval at the PC and the one-time token: if someone else used the code first, the real phone's scan fails.
- **Ephemeral ECDH** means someone who recorded the exchange, even with the QR code, cannot learn `S`.
- **The secret is created, saved and only then sent**, and only after approval, so a denied or abandoned pairing leaves nothing behind.
- The channel id 6 in the nonce is used only for `sealed_secret`; `K_pair` is used once.

### 7.3 Rules
- The host handles one pairing connection at a time. A connection with a wrong token proof, a wrong first message, a failed commitment check or an invalid key does not use up the token: the host keeps waiting for the real phone. A pairing that reaches the approval step ends the host's `pair` command whatever the answer; the token is then spent.
- The user has `PAIR_APPROVAL_TIMEOUT` to answer; no answer is a denial. A phone that is denied (or whose pairing could not be saved) receives `PAIR_RESULT(0)`.
- `device_name` is chosen by the phone and untrusted; the host shows it with control characters replaced and at most 40 characters.
- `lanrd-host pair --yes` approves without asking. It exists for scripts and tests; it removes the approval step, so it is not for pairing a real phone.
- A phone paired with an older host (protocol version 1, whose QR code held the shared secret) must pair again.

## 8. Session behavior (summary)
- **Keepalive:** the client sends PING every 1000 ms, and the host answers with PONG. Either side ends the session after 3000 ms with no control message.
- **Stream start/restart:** the host sends STREAM_CONFIG(epoch, first_frame_id, …); the client resets its assembler and decoder for that epoch and answers START(epoch); only then does the host start the encoder. Video from any other epoch is dropped. The first frame of each epoch is an IDR.
- **RESTART_ENCODER(epoch)** is acted on only if `epoch` is still current, at most once per `RESTART_MIN_INTERVAL` (later requests are deferred, not dropped). While waiting for a new epoch, the client repeats it every `RESTART_RESEND`.
- **One session at a time:** a new connection that authenticates replaces the current session. ERROR `BUSY` means too many unauthenticated connections are pending.
- **STOP** ends the session immediately.

## 9. Discovery (multicast DNS, not part of a session)

So a phone can find its PC after the PC's IP address changed, the host announces a DNS-SD service on the local network (mDNS, UDP 5353, link-local only; Windows `DnsServiceRegister`). It can be turned off with `"discovery": false` in `config.json`.

| Record | Value |
|---|---|
| Service type | `_lanrd._tcp` |
| Instance name | `lanrd-<16 lowercase hex chars of the host id>` |
| SRV | the control port, on the host name `<DNS host name>.local` |
| A | the PC's IPv4 addresses (Windows adds them) |
| TXT | `id=<16 lowercase hex chars>`, `v=<protocol version, 2>` |

**Nothing in the announcement is trusted or secret.** The host id is also in the pairing URI and is shown on the phone. A client takes an address from an announcement whose `id` equals the id it was paired with, and connects to it exactly as it would to the address in its pairing URI: the handshake (section 3) still proves that the host knows the phone's secret, so a forged announcement can at most make a connection fail, and the client then falls back to the address from pairing. Announcements are never used to start pairing.
