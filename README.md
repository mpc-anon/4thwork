# Multi-party sample alignment

Run two sample-alignment queries with a designated receiver, `P1`.
For private input sets `X1, ..., Xm` with `m >= 3`, let `A` be the
intersection of the first `m - 1` sets. The **intersection** query returns
`A ∩ Xm`. The **asymmetric difference** query returns `A ∖ Xm`.
The [receiver leakage policy](#receiver-leakage-policy) covers both
queries.

The repository contains a Python reference for the earlier protocol,
a C++ benchmark using RR22 and libOTe, and verified Docker measurements
for both the earlier separate-opening path and the current blinded
reconstruction path.

## Visual overview

```mermaid
mindmap
  root((Sample alignment))
    Understand the protocol
      Intersection
      Asymmetric difference
      Permitted receiver leakage
    Verify a small run
      Python reference
      Three-party example
      Native smoke checks
    Reproduce with Docker
      Inspect engine and CPU
      Build the experiment image
      Start the matrix in the background
    Read the measurements
      3, 5, and 10 parties
      65536 to 1048576 identifiers per party
      Offline and online wall time and bytes sent
      Compare phases and validate outputs
```

## Start here

| To do this | Start here |
|---|---|
| Configure Docker and build the same native backend | [Docker setup, targets, and dependency pins](REPRODUCE.md#1-prepare-the-host) |
| Understand the inputs and outputs from a concrete example | [Three-party walkthrough](#quickstart-three-parties) |
| Run the full benchmark in the background | [Benchmark launch commands](REPRODUCE.md#4-launch-the-matrix-in-the-background) |
| Run the simulated LAN and WAN benchmarks | [TCP network experiments](REPRODUCE.md#6-run-the-simulated-lan-and-wan-experiments) |
| Inspect the measured values and reproduce their units | [Dataset, metric definitions, and measured matrix](bench/baseline/README.md) |
| Review the code and leakage model | [Implementation map](#implementation-map) and [receiver leakage policy](#receiver-leakage-policy) |

## Quickstart: three parties

Build from the repository root. Docker commands below also work in
Windows PowerShell when Docker Desktop is using Linux containers.
The [reproduction guide](REPRODUCE.md) covers the host checks, image
configuration, output mounts, and background execution.

```sh
docker version
docker build --platform linux/amd64 --target reference -t 4thwork-reference .
docker run --rm 4thwork-reference -m unittest discover -s tests -v
docker run --rm 4thwork-reference -m align --input examples/three-parties.json --query intersection
docker run --rm 4thwork-reference -m align --input examples/three-parties.json --query difference
```

The example file has a JSON array of identifier strings for each party.
It returns `["bao"]` for intersection and `["alice"]` for asymmetric
difference. Duplicate strings within a party are treated as one record.
The output keeps the order from `P1`. The reference test suite includes
3-, 5-, and 10-party cases and compares both queries against a cleartext
oracle. [Example input](examples/three-parties.json) · [Tests](tests/test_protocol.py)

## Native build and checks

```sh
docker build --platform linux/amd64 --target experiment -t 4thwork-experiment .
docker run --rm 4thwork-experiment align-native 3 8 intersection 1
docker run --rm 4thwork-experiment align-native 3 8 difference 1
docker run --rm 4thwork-experiment align-native 10 8 difference 1
```

The positional arguments are `parties exponent query threads`. An
exponent of `8` means 256 identifiers **per party**. Each command should
report `verified: true` and 32 matches. The two panels below are
rendered from the saved Docker build log and the recorded smoke JSON.
[Build log excerpt](bench/baseline/build-excerpt.txt) · [Smoke records](bench/baseline/smoke.json)

![Actual Docker build log excerpt showing align-native built and the experiment image packaged](docs/images/docker-build.png)

![Three recorded native smoke checks, each showing verified true and 32 matches](docs/images/native-smoke.png)

On Windows, `run-docker-experiment.cmd` performs the native build,
these three checks, and the detached matrix launch. The batch only
starts if the checks pass. The manual commands and container resource
notes are in the [reproduction guide](REPRODUCE.md#4-launch-the-matrix-in-the-background).

## Measured batch

The published batch ran **30 cases**, with 3, 5, and 10 parties,
five input sizes per party (`2^16` through `2^20`), and two queries.
Each case ran once. Two cases ran concurrently, with one requested
native worker per primitive invocation. Every result matched the
synthetic oracle. [Run manifest](bench/baseline/manifest.json) · [Validation record](bench/baseline/validation.json)

| Largest case | Wall time | Process CPU | Bytes sent |
|---|---:|---:|---:|
| 10 parties, `2^20` each, intersection | 5.83 s | 5.81 CPU-s | 424,382,484 |
| 10 parties, `2^20` each, asymmetric difference | 32.85 s | 33.06 CPU-s | 450,445,444 |

The transport is local coproto. Wall times reflect the concurrent run,
and byte counts are the sum of endpoint sends. The dataset page lists
all parameter combinations and explains the five measured phases.
[Measured matrix and data dictionary](bench/baseline/README.md) · [CSV](bench/baseline/metrics.csv)

![Recorded matrix validation summary showing 30 verified cases and measured totals for the largest two cases](docs/images/batch-results.png)

## Simulated LAN and WAN

### Blinded reconstruction with preprocessed gathering

Run `run-docker-network.cmd beaver-prepared-full` to reproduce the
current online evaluation. It runs each party in its own process.
Helpers act concurrently, and the last-party predicate test overlaps
the aggregation and label branch. The three reconstruction parties
prepare Beaver triples and align the two slot layouts before the
online timer starts. The receiver opens the final blinded value for
each candidate. All 60 cases passed the per-candidate correctness check.

| Query, 10 parties, 2^20 items each | LAN output | WAN output | P1 online communication |
|---|---:|---:|---:|
| Intersection | 5.24 s | 23.08 s | 284.81 MiB |
| Asymmetric difference | 32.65 s | 49.06 s | 330.73 MiB |

Communication follows Dong et al.'s benchmark convention and counts
P1's online sends plus receives, in MiB. The CSV also reports aggregate
online CPU time and the system-wide sum of sends.
[Data and definitions](bench/beaver-online-results/README.md) · [Reproduction steps](REPRODUCE.md#test-output-only-reconstruction-with-offline-beaver-triples)

### Earlier separate-opening benchmark

The TCP runs verified the full 30-case matrix under each network profile.
LAN and WAN shared one Docker Desktop host and used separate network
namespaces, with one case running at a time per profile. Mean measured
RTT was 0.529 ms on LAN and 80.246 ms on WAN.

| 10 parties, \(2^{20}\) identifiers each | LAN offline / online | WAN offline / online | Total MB, either profile |
|---|---:|---:|---:|
| Intersection | 0.356 s / 8.22 s | 2.237 s / 33.34 s | 424.4 |
| Asymmetric difference | 0.354 s / 35.02 s | 2.266 s / 62.15 s | 450.4 |

[Measurements, calibration, and smoke records](bench/network-results/README.md) · [Docker commands](REPRODUCE.md#6-run-the-simulated-lan-and-wan-experiments)

## Implementation map

| Path | What it contains |
|---|---|
| [Python driver](align/protocol.py) | Label preparation, correlated OKVS exchange, predicate tests, and receiver reconstruction |
| [Python primitives](align/primitives.py) | DH-based batch OPPRF, GMW secret-shared equality, batch ssPMT, and DH-based ROT |
| [Python OKVS and channel](align/) | Dense linear OKVS, framed socket-pair transport, and byte accounting for the reference run |
| [Native benchmark](native/align_bench.cpp) | RR22 Baxos, VOLE-OPPRF, secret-shared membership via RR22 circuit PSI, SoftSpoken random OT, and per-phase measurements |
| [Build adapter](native/prepare.py) | Archive integrity checks and API compatibility changes for the pinned volePSI/libOTe pair |
| [Batch runner](bench/run.py) | Case scheduling, per-case verification, error logs, and JSON/CSV output |
| [TCP network runner](bench/network.py) | Isolated loopback shaping, measured RTT and TCP goodput, and verification for LAN and WAN |
| [Dockerfile](Dockerfile) | `reference`, `experiment`, and `network` build targets |

## Receiver leakage policy

The `beaver-prepared-full` experiment targets disclosure of the final
set to P1 under static semi-honest corruption. Its model assumes private
authenticated links, fresh correlations, and an admissible coalition
that excludes joint corruption of P1 and P2. The blinded reconstruction
opens one combined value. The end-to-end analysis also depends on the
randomized OKVS encoding and private primitive assumptions. Benchmark
checks establish output correctness on the measured inputs.

The earlier separate-opening baseline gives `P1` both component bits
for each candidate `x` in `X1`:

- `A(x)`, whether `x` belongs to every one of the first `m - 1` sets.
- `B(x)`, whether `x` belongs to `Xm`. The difference branch evaluates
  absence, from which `P1` can infer the membership bit.


## References

- [Dong et al., Multi-Party Private Set Operations from Predicative Zero-Sharing, CCS 2025](https://eprint.iacr.org/2025/640)
- [Chou and Orlandi, The Simplest Protocol for Oblivious Transfer](https://eprint.iacr.org/2015/267)
- [Raghuraman and Rindal, Blazing Fast PSI from Improved OKVS and Subfield VOLE](https://eprint.iacr.org/2022/320)
- [volePSI](https://github.com/Visa-Research/volepsi) and [libOTe](https://github.com/osu-crypto/libOTe)
