# Blinded reconstruction with preprocessed gathering

The recorded Docker run verified 60 cases. Each simulated profile
covers 3, 5, and 10 parties, input sizes from 2^16 through 2^20 per
party, and both queries. Each configuration ran once. Parties ran
concurrently within each case, with one requested native worker per
primitive. The two profiles ran in sequence on one WSL 2 host with
16 logical CPUs available to the container.

| Profile | Configured RTT | Measured mean ping RTT | Configured shared rate |
|---|---:|---:|---:|
| LAN | 0.2 ms | 0.378 ms | 1,000 Mbit/s |
| WAN | 80 ms | 80.330 ms | 200 Mbit/s |

Linux `netem` shapes loopback TCP during the online phase. The
parties generate triples and prepare private gathering before this
phase over unshaped loopback. The reported online times exclude
input generation, TCP setup, and verification.

- [`online-costs.csv`](online-costs.csv) contains 60 case-level records.
  `p1_online_seconds` is elapsed time from the common online start to
  P1's output. `all_party_online_seconds` ends at the latest party
  completion. `online_cpu_seconds` sums process CPU time over all parties.
- [`online-per-party.csv`](online-per-party.csv) contains 360 party-level
  records. `tx_bytes` counts bytes sent by that party. `rx_bytes` is the
  corresponding sum from peer send counters.
- `p1_online_comm_bytes` adds P1's sent and received bytes, following
  the MPSO benchmark convention. Divide by 2^20 for MiB.
  `online_tx_bytes` instead sums sends across the whole system. The
  counters are measured at coproto endpoints and exclude TCP/IP
  headers and transport retransmissions.
- [`lan-manifest.json`](lan-manifest.json) and
  [`wan-manifest.json`](wan-manifest.json) record the image and case
  parameters. The calibration files retain the configured network and
  measured RTT. [`validation.json`](validation.json) records completion.

[Docker reproduction and CSV export](../../REPRODUCE.md#test-output-only-reconstruction-with-offline-beaver-triples)
