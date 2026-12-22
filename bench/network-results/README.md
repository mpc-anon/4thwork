# Simulated LAN and WAN measurements

The experiments ran under Docker Desktop with the WSL 2 Linux engine on
an Intel Core i5-1340P host with 16 logical CPUs visible to the
containers. The 30 settings in each profile combine 3, 5, or 10 parties,
input sizes of \(2^{16}\) through \(2^{20}\) identifiers per party, and two
queries. Each setting ran once with one requested native worker per
primitive. The two profiles ran concurrently in separate containers.
All 60 results passed the synthetic correctness oracle.

| Profile | Configured RTT | Mean ping RTT | Rate setting | 8 MiB TCP goodput | Data |
|---|---:|---:|---:|---:|---|
| LAN | 0.2 ms | 0.529 ms | 1,000 Mbit/s | 954.4 Mbit/s | [CSV](lan/metrics.csv) · [Manifest](lan/manifest.json) · [Case records](lan/summary.json) · [Calibration](lan/network.json) · [Smoke](lan/smoke/) |
| WAN | 80 ms | 80.246 ms | 200 Mbit/s | 73.4 Mbit/s | [CSV](wan/metrics.csv) · [Manifest](wan/manifest.json) · [Case records](wan/summary.json) · [Calibration](wan/network.json) · [Smoke](wan/smoke/) |

The rate setting applies to one shared loopback queue per container.
TCP goodput measures one 8 MiB transfer including its application
acknowledgement. It depends on transport behavior as well as the rate
setting and RTT. The queue counters recorded no drops in either run.

CSV values use seconds and bytes. Each case has five phase rows plus
online and total aggregates. Online time covers the four phases after
offline preparation and includes verification of the output. The case
records separately report the initial TCP connection setup time.
Communication sums coproto endpoint sends and excludes TCP/IP headers
and transport retransmissions. MB in the README means \(10^6\) bytes.

[Docker reproduction steps](../../REPRODUCE.md#6-run-the-simulated-lan-and-wan-experiments)
