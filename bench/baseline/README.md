# Initial Docker benchmark

All 30 cases passed the synthetic oracle in one measured run.
Each case ran once on Docker Desktop (Linux containers, WSL 2,
x86-64, 16 logical CPUs visible). The runner launched up to two cases
concurrently with one requested worker per primitive. The native image
ID is recorded in the manifest. [Run manifest](manifest.json) ·
[Validation record](validation.json)

## Inputs and oracle

Each case constructs disjoint identifier domains to control overlap.
There are n identifiers per party. Exactly n/8 appear in every party's
set, so the intersection returns n/8 identifiers. A separate group of
n/8 appears in the first m - 1 sets and is absent from the last party's
set. The asymmetric difference returns that group. Remaining
identifiers are party-specific. The binary checks the output decision
for every candidate at P1, including candidates outside the expected
answer.

The Cartesian product consists of 3, 5, and 10 parties, sizes 2^16
through 2^20 per party, and the intersection and asymmetric difference
queries. The native smoke checks use 256 identifiers per party and
expect 32 matches. [Recorded smoke checks](smoke.json)

## Complete measured matrix

The table shows totals for each case. MB means 1,000,000 bytes.
See the [CSV](metrics.csv) for the original precision and per-phase readings.

| Parties | Identifiers per party | Intersection wall (s) | Intersection CPU (s) | Intersection sent (MB) | Difference wall (s) | Difference CPU (s) | Difference sent (MB) |
|---:|---:|---:|---:|---:|---:|---:|---:|
| 3 | 2^16 (65,536) | 0.21 | 0.20 | 17.1 | 1.96 | 1.97 | 18.5 |
| 3 | 2^17 (131,072) | 0.48 | 0.48 | 33.5 | 3.82 | 3.84 | 36.4 |
| 3 | 2^18 (262,144) | 0.88 | 0.88 | 66.4 | 7.92 | 7.97 | 72.4 |
| 3 | 2^19 (524,288) | 2.11 | 2.11 | 132.5 | 15.47 | 15.59 | 145.0 |
| 3 | 2^20 (1,048,576) | 4.86 | 4.86 | 264.9 | 32.54 | 32.86 | 291.0 |
| 5 | 2^16 (65,536) | 0.26 | 0.26 | 19.9 | 2.19 | 2.19 | 21.3 |
| 5 | 2^17 (131,072) | 0.49 | 0.48 | 39.2 | 4.37 | 4.39 | 42.1 |
| 5 | 2^18 (262,144) | 1.20 | 1.19 | 77.8 | 8.20 | 8.25 | 83.8 |
| 5 | 2^19 (524,288) | 2.43 | 2.42 | 155.3 | 16.22 | 16.33 | 167.8 |
| 5 | 2^20 (1,048,576) | 5.57 | 5.55 | 310.5 | 34.90 | 35.18 | 336.6 |
| 10 | 2^16 (65,536) | 0.31 | 0.30 | 26.9 | 2.29 | 2.28 | 28.4 |
| 10 | 2^17 (131,072) | 0.67 | 0.67 | 53.3 | 4.41 | 4.42 | 56.2 |
| 10 | 2^18 (262,144) | 1.36 | 1.34 | 106.2 | 8.76 | 8.81 | 112.2 |
| 10 | 2^19 (524,288) | 2.73 | 2.71 | 212.1 | 17.09 | 17.20 | 224.6 |
| 10 | 2^20 (1,048,576) | 5.83 | 5.81 | 424.4 | 32.85 | 33.06 | 450.4 |

## Data dictionary

| Column | Meaning |
|---|---|
| parties | Number of parties in the case |
| exponent | Base-2 exponent for the per-party input size |
| elements_per_party | Per-party input size, equal to 2 raised to exponent |
| query | intersection or difference |
| trial | One-based repetition index |
| threads | Requested native worker count per primitive |
| matches | Number of identifiers returned after checking every candidate |
| phase | offline, okvs_aggregation, label_membership, last_party_test, reconstruction, or total |
| wall_seconds | Elapsed time for the phase. The total sums the consecutive phases. |
| cpu_seconds | Process CPU time across all endpoint and native worker threads |
| tx_bytes | Sum of coproto sender-side byte counters across directions. Each transmission contributes once. |

Each case contributes five phase rows and one total row. Synthetic
input generation is outside the measurement. Base setup invoked
by a primitive is included in its phase. The transport consists
of in-process coproto sockets, so the measurements describe local,
concurrent execution. Individual host CPU and RAM limits, a timing
distribution from repeated runs, and LAN/WAN latencies were not
recorded for this batch.

## Provenance

- [metrics.csv](metrics.csv) holds the 180 phase and total rows exported by the runner.
- [manifest.json](manifest.json) records the image ID, set sizes, queries and worker counts.
- [validation.json](validation.json) extracts the expected and verified counts and the failures field from the runner summary.
- [build-excerpt.txt](build-excerpt.txt) contains lines from the recorded native image build.
- [smoke.json](smoke.json) contains the three JSON records emitted by the native executable during smoke testing.
- The PNG panels in the project README are rendered views of these recorded values.
