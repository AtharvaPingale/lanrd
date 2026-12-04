# Latency and loss-recovery results

Measurements go here as they are taken.

- **Loss recovery (end-to-end tests):** unrecovered-frame rates with and without NACK.
- **Glass-to-glass:** 50 samples; median and p95. Network and decode times are measured by the overlay; "capture + encode + display" is **derived** (glass-to-glass − network − decode) and labeled as such.
- **Experiments:** one variable per run, with results.

## Loss recovery (end-to-end tests, loopback)

2026-11-28. Host and `lanrd-test-client` on the same PC (loopback, min RTT about 0.1 ms), NVENC intra-refresh, 3440x1440@60, 20 Mbps, 10 s per run (about 585 frames). Loss is simulated on the client's received datagrams, retransmissions included (`tools/test_client`). Unrecovered = abandoned / (emitted + abandoned).

| Scenario | Packet loss | Unrecovered frames | Target (§9.3) |
|---|---|---|---|
| Clean | 0 | 0 | — |
| Random loss, NACK on | 1% | 0 (0%) | ≤ 0.2% |
| Burst loss, NACK on | 5% in bursts of 4 | 0 (0%) | ≤ 0.5% |
| Whole-frame loss, NACK on | 1% of frames (original and first resend) | 1 (0.17%) | ≤ 0.2%, every loss detected (7/7) |
| **Baseline, NACK off** | 1% | **167 (29.3%)** | recorded for comparison |

At about 35 packets per frame, 1% packet loss hits roughly 30% of frames; NACK with identical resends recovers all of them on loopback. A 60 s clean run delivered 3572 frames (about 59.5 fps) with zero access units lost on the host. These are loopback numbers: The Wi-Fi results are in the README.

