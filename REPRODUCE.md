# Docker reproduction and benchmark procedure

Follow the steps in order. The `reference` image runs the Python
implementation and unit tests. The `experiment` image builds the C++
backend used for the published measurements. The Python tests passed
and the native image passed the three recorded smoke checks. The
[initial benchmark](bench/baseline/README.md) contains all 30 verified
large-set cases.

## 1. Prepare the host

Use x86-64 with AES-NI, PCLMULQDQ and AVX2. On Windows, use Docker
Desktop with Linux containers. On Linux, use Docker Engine. Open a
terminal that can access the Docker engine, then enter the repository:

```sh
git clone https://github.com/mpc-anon/4thwork.git
cd 4thwork
docker version
docker info --format '{{.OSType}}/{{.Architecture}}'
```

Look for both `Client` and `Server` in `docker version`. The experiment
uses a Linux x86-64 server. If only the client responds, check whether
Docker Desktop is running under the Windows user who opened this
terminal. For a new host, start with one job on the largest cases to
observe the available memory and CPU capacity.
[Docker Desktop Windows permissions](https://docs.docker.com/desktop/setup/install/windows-permission-requirements/)

## 2. Verify the reference implementation

```sh
docker build --platform linux/amd64 --target reference -t 4thwork-reference .
docker run --rm 4thwork-reference -m unittest discover -s tests -v
docker run --rm 4thwork-reference -m align --input examples/three-parties.json --query intersection
docker run --rm 4thwork-reference -m align --input examples/three-parties.json --query difference
```

The suite includes seven tests. The two example outputs contain `bao`
and `alice`, respectively. The Python implementation provides a
correctness reference. Use the native target for the performance table.

## 3. Build and smoke-test the native backend

```sh
docker build --platform linux/amd64 --target experiment -t 4thwork-experiment .
docker run --rm 4thwork-experiment align-native 3 8 intersection 1
docker run --rm 4thwork-experiment align-native 3 8 difference 1
docker run --rm 4thwork-experiment align-native 10 8 difference 1
```

The binary takes `parties exponent query threads`. It generates
`2^exponent` identifiers per party, checks every candidate against the
synthetic oracle, then emits a JSON record. Each smoke case should
return `"verified": true` with 32 matches. A nonzero exit code indicates
a build or execution failure when using the launcher.
[Recorded Docker build excerpt](bench/baseline/build-excerpt.txt) · [Recorded smoke checks](bench/baseline/smoke.json)

| Configuration | Value |
|---|---|
| Platform | `linux/amd64` |
| Reference base | Python 3.12.12 slim-bookworm, pinned by image digest |
| Python cryptography | PyNaCl 1.6.2 |
| Native base | PUPSI-compatible FastUPSI image, pinned by image digest |
| volePSI | `ec76012ed516e25d3f460af9b8680e1140a5d491` |
| libOTe | `d0e499206d1d4d16c6b4ca6c0e712490e0632f80` |
| Native build options | Release, GMW, circuit PSI, OPPRF and SoftSpokenOT |
| OKVS | RR22 Baxos, GF(2^128) values, weight 3, target bin size 16,384 |
| Statistical parameter | 40 |
| Membership | RR22 VOLE-OPPRF, three hash choices and one mask per slot |
| Non-membership | Zero-payload circuit PSI for shared membership, followed by SoftSpoken random OT with field parameter 5 |

The build verifies SHA-256 digests of the volePSI and sparsehash
archives and applies an adapter for the pinned libOTe API.
[Image definitions](Dockerfile) · [Archive checks and adapter](native/prepare.py) · [PUPSI dependency manifest](https://github.com/mpc-anon/PUPSI/blob/main/native/rr22/manifest.json)

## 4. Launch the matrix in the background

On Windows, run this in Command Prompt from the repository root:

```cmd
run-docker-experiment.cmd
```

It builds the native image, runs the three smoke checks in step 3,
and launches a detached matrix with two concurrent cases. The script
prints the container name and host results directory. Check the
`*-build-and-smoke.log` file in `results/` if the launcher stops before
printing the container ID.

To launch manually after step 3, use the following commands. Keep the
results directory on the host so it survives container removal. Use a
new container name and output directory for each batch.

**PowerShell**

```powershell
$dest = (New-Item -ItemType Directory -Force results).FullName
$image = docker image inspect 4thwork-experiment --format '{{.Id}}'
docker run -d --name 4thwork-matrix --mount "type=bind,source=$dest,target=/results" -e "ALIGN_IMAGE_ID=$image" 4thwork-experiment python3 -m bench.run --parties 3 5 10 --exponents 16 17 18 19 20 --queries intersection difference --jobs 2 --threads 1 --repeats 1 --output /results/batch-01
docker logs --tail 30 4thwork-matrix
```

**Bash**

```bash
mkdir -p results
image=$(docker image inspect 4thwork-experiment --format '{{.Id}}')
docker run -d --name 4thwork-matrix --mount "type=bind,source=$(pwd)/results,target=/results" -e "ALIGN_IMAGE_ID=$image" 4thwork-experiment python3 -m bench.run --parties 3 5 10 --exponents 16 17 18 19 20 --queries intersection difference --jobs 2 --threads 1 --repeats 1 --output /results/batch-01
docker logs --tail 30 4thwork-matrix
```

Use `--jobs` for independent concurrent cases and `--threads` for native
workers requested per primitive invocation. The protocol can use
simultaneous endpoint threads within a case. The published run used
`--jobs 2 --threads 1 --repeats 1`. For an isolated wall-time series use
`--jobs 1`; for repeated measurements use the same concurrency for
each repetition. Record the CPU model, available RAM, Docker resource
limits, image ID, and repository revision when comparing hosts.

## 5. Verify completion and read the data

```sh
docker logs --tail 30 4thwork-matrix
docker inspect 4thwork-matrix --format '{{.State.Status}} {{.State.ExitCode}}'
```

Substitute the container name printed by the launcher if it differs.
A completed run reports `exited 0`. In the output directory,
`summary.json` should have `verified = expected` with an empty
`failures` object. For the configuration above, both counts should
equal 30. A running batch writes per-case JSON and logs as jobs finish.
Use `metrics.csv` after the batch exits. [Published data and field definitions](bench/baseline/README.md)

The benchmark exercises the protocol with synthetic identifiers
through in-process coproto sockets. The elapsed times describe local
execution under the recorded concurrency. Both CPU and communication
metrics are aggregate system costs for a case. The [receiver leakage
policy](README.md#receiver-leakage-policy) applies to the native and
reference configurations.

## 6. Run the simulated LAN and WAN experiments

The TCP benchmark runs the same two queries and input matrix from step 4.
Each container runs one case at a time with one requested native worker
per primitive invocation and one repetition. A case uses persistent
loopback TCP channels between logical endpoints. Both profiles can run
concurrently in separate containers on the same host.

| Profile | One-way delay | Nominal RTT | Shared loopback rate |
|---|---:|---:|---:|
| LAN | 100 µs | 0.2 ms | 1,000 Mbit/s |
| WAN | 40 ms | 80 ms | 200 Mbit/s |

The Docker host kernel must support Linux `sch_netem`. Each container
runs with `--network none` and `--cap-add NET_ADMIN`. The runner checks
that its network namespace contains only `lo` before shaping traffic.
All logical TCP links in that container share the loopback queue.
Actual RTT and achievable throughput are recorded during calibration.

On Windows, run `run-docker-network.cmd` from the repository root in
Command Prompt. It builds the image, verifies three small cases under
each profile, and launches the two detached runs if both checks succeed.
It prints the log and per-profile result locations. On Bash, use:

```bash
docker build --platform linux/amd64 --target network -t 4thwork-network .
mkdir -p results
dest=$(mktemp -d "$(pwd)/results/network.XXXXXX")
image=$(docker image inspect 4thwork-network --format '{{.Id}}')
for profile in lan wan; do
  docker run --rm --network none --cap-add NET_ADMIN \
    --mount "type=bind,source=$dest,target=/results" -e ALIGN_ISOLATED_NETWORK=1 \
    "$image" python3 -m bench.network "$profile" --smoke --output "/results/$profile-smoke" || exit 1
done
for profile in lan wan; do
  docker run -d --name "4thwork-$(basename "$dest")-$profile" \
    --network none --cap-add NET_ADMIN \
    --mount "type=bind,source=$dest,target=/results" \
    -e ALIGN_ISOLATED_NETWORK=1 -e "ALIGN_IMAGE_ID=$image" \
    "$image" python3 -m bench.network "$profile" --output "/results/$profile"
done
```

For each profile, check the container exit status and the corresponding
`summary.json`. Each summary should report 30 verified cases with an
empty `failures` object. The adjacent `*-network.json` records the
configured profile, ping RTT, an 8 MiB TCP goodput check, and queue
counters. `metrics.csv` contains per-phase rows and `online` and
`total` aggregates. Offline wall time is the time for the preparation
phase. Online wall time sums OKVS aggregation, label membership, the
last-party test, and reconstruction with correctness checking. TCP
connection setup is recorded separately in each case JSON. Transmitted
bytes sum the coproto send counters across the endpoints. TCP/IP headers
and retransmissions are outside this accounting.

## 7. Run the one-process-per-party experiment

This variant runs each party in a separate native process. Each process
generates only its own synthetic input and exchanges protocol messages
over TCP. Helpers compute and send their encodings concurrently. The
last-party test runs independently of the aggregation and label test.
The experiment simulates separate endpoints with one physical host
and the shared loopback queue described in step 6.

On Windows, start the experiment from Command Prompt.

```cmd
run-docker-network.cmd distributed
```

The script validates small cases under both profiles and starts a
detached container. It runs LAN and WAN in sequence, with one case
in flight at a time. For a manual launch after building the `network`
target, use the container options in step 6 and add `--distributed`
to `python3 -m bench.network`. Use the flag for both smoke and full runs.
The full `summary.json` should show 30 verified configurations per profile.

- `party-metrics.csv` reports each party's wall time from synchronized
  phase start, process CPU time, and bytes sent and received. Wall time
  includes communication and dependency waits. CPU time includes all
  threads in that process.
- `case-metrics.csv` reports P1's completion time, the latest party
  completion time, aggregate process CPU time, and bytes transmitted
  over all links. A directional byte count is attributed to its sender
  and identifies the counterpart's received bytes. The total sums sends once.
- Input generation, public OKVS parameter setup, and TCP establishment
  precede offline timing. The correctness oracle runs after P1's online
  timer stops. Phase times exclude the harness synchronization barriers.

For comparison with other protocols, use P1's online completion time
as the output latency. The completion time of the slowest party is the
maximum, over all parties, of elapsed time from the common phase start.
To report an offline-plus-online cost, add the latest offline completion
and P1's online completion. For all-party completion, add the latest
offline completion and the latest online completion instead. These are
sums of the two timed phases and exclude the barrier between them.
TCP establishment is reported separately in each case JSON. CPU time
for the whole system is the sum of party CPU times. Total communication
in either phase is the sum of party sends. Received bytes are the
corresponding sends attributed to their destinations and must not be
added again. TCP/IP headers and retransmissions are outside these counts.
Use seconds and decimal MB for published tables.

### Local worker-count screening

After other benchmarks finish, run `run-docker-network.cmd tune` on
Windows. This tests both queries at ten parties and `2^20` identifiers
per party with one, two, and four workers requested for predicate work.
Each process uses one worker for the OKVS aggregation code in every trial.
Each trial still uses a separate process per party. Output includes
CPU affinity and cgroup resource limits, the time at which P2 finishes
aggregation, and the times at which P1 receives the last share needed
for each predicate. Each worker setting is a screening observation.
Repeat the selected settings before using the results as final comparisons.

### Profile the asymmetric difference test

Run `run-docker-network.cmd profile` to profile the difference test
with 3 and 10 parties and `2^16` and `2^20` identifiers per party.
Each LAN and WAN case uses one worker per primitive and retains the
ordinary correctness check. `match-breakdown.csv` reports endpoint
wall time and send-counter deltas for hash and input preparation,
OPPRF, secret-shared equality in circuit PSI, and random OT with share
construction. Hash preparation includes seed exchange. The equality
phase includes its circuit setup and extraction of the Boolean shares.
These stage wall times include waits and can overlap between endpoints.
Use the per-party CPU fields for CPU accounting and the case-level
send totals for end-to-end communication.

### Test output-only reconstruction with offline Beaver triples

Run `run-docker-network.cmd beaver` for the initial validation batch.
The script checks the native implementation at small sizes, then runs
both queries in LAN and WAN with 3, 5, and 10 parties and `2^10` and
`2^12` identifiers per party. The three reconstruction parties generate
triples over GF(2^128) using pairwise SoftSpoken ROT in the timed offline
phase. One triple is consumed per candidate. Online private gathering
uses an OT-based switching network to align the independently placed
OPPRF and membership-test shares. Raw sender masks and private slot maps
stay with their holders. Only the blinded combined value is opened to P1.

After checking the pilot output and resource usage, `beaver-full` runs
the corresponding `2^16` through `2^20` matrix. Each profile has its own
case-level and party-level CSV, calibration, manifest, and native logs.
The current bit-decomposition triple backend transmits one field-element
correction per choice per directed pair, and its offline traffic must be
included in any comparison. The security model assumes authenticated
private party-to-party channels. The isolated Docker loopback connections
serve as the local benchmark transport.

`run-docker-network.cmd beaver-online` runs the full matrix with
LAN/WAN shaping applied only to the online phase. Each case generates
all its own triples over unshaped loopback TCP. The harness enables
the calibrated profile at the offline-to-online barrier and starts
the online clocks afterward. The offline metrics include process CPU
time per party, its maximum and sum across parties, and actual sent
bytes. The unshaped offline wall time is retained as a host metric.
The online output wall time includes network delay and communication
waits. An offline CPU time and an online wall time have different
units of accounting and should not be added as protocol latency.

`run-docker-network.cmd beaver-prepared` checks the implementation
that computes the gather correlations before the timed online phase.
The receiver determines the layouts from its local candidates and
its seeds. The parties privately align random vectors during setup.
The bOPPRF branches program already-aligned masks. In the difference
branch, the last party sends one vector of ROT blocks masked by an
independent preprocessed vector. No input bucket contents are sent.
If the validation succeeds, `beaver-prepared-full` applies the same
path to the full input matrix with online-only LAN and WAN shaping.
For the paper's online comparison, follow the Dong et al. MPSO
benchmark and report P1's online traffic in both directions in MiB
(one MiB is 2^20 bytes). Sum P1's online send bytes and the online bytes
sent to P1 by its peers. The system-wide sent-byte total remains a
separate CSV field. Report online process CPU time and P1's online
output latency separately.

For an equivalent sequential Linux batch, build the `network` target
from step 6 and run the following commands from the repository root:

```bash
mkdir -p results/beaver-online
dest="$(pwd)/results/beaver-online"
image=$(docker image inspect 4thwork-network --format '{{.Id}}')
docker run --rm --network none --cap-add NET_ADMIN \
  --mount "type=bind,source=$dest,target=/results" \
  -e ALIGN_ISOLATED_NETWORK=1 -e "ALIGN_IMAGE_ID=$image" "$image" sh -c '
    for p in lan wan; do
      python3 -m bench.network "$p" --distributed --beaver --online-only --prepared-gather --smoke --output "/results/$p-smoke" || exit 1
    done
    for p in lan wan; do
      python3 -m bench.network "$p" --distributed --beaver --online-only --prepared-gather --full-scale --output "/results/$p" || exit 1
    done'
python3 bench/export_beaver_online.py "$dest" "$dest/verified"
```

The exporter validates both matrices and the per-party send/receive
ledger before writing `online-costs.csv` and `online-per-party.csv`.
Use a fresh results directory for each run.
