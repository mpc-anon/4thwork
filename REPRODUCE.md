# Docker reproduction and benchmark procedure

The repository has two Docker targets. `reference` runs the existing
Python correctness tests. `experiment` compiles the C++ benchmark using
the pinned RR22 build environment. Use the C++ binary for the large-set
matrix.

## Validation status

The seven Python reference tests passed locally. The native image built
successfully and passed three smoke cases at 256 identifiers per party.
The [initial measured batch](bench/baseline/README.md) verified all 30
large-set cases. It records one repetition with two concurrent cases.

## 1. Prepare the host

Use an x86-64 host with Docker and the native instruction sets supported
by the RR22 container (AES-NI, PCLMULQDQ and AVX2). On Windows, use Docker
Desktop with Linux containers. Confirm that Docker can reach the engine:

```text
docker version
```

The output should include both a Client and a Server section. Build and
run from the directory containing this file, `Dockerfile`, and `native/`.
Keep enough free RAM and disk for several simultaneous processes. Start
with one job for the largest case when the memory requirement on your
host is unknown.

## 2. Verify the reference protocol

```text
docker build --platform linux/amd64 --target reference -t 4thwork-reference .
docker run --rm 4thwork-reference -m unittest discover -s tests -v
docker run --rm 4thwork-reference -m align --input examples/three-parties.json --query intersection
docker run --rm 4thwork-reference -m align --input examples/three-parties.json --query difference
```

The suite covers 3, 5 and 10 parties with 8 synthetic identifiers per
party. The example should return `bao` for intersection and `alice`
for asymmetric difference.

## 3. Build and smoke-test the native experiment

```text
docker build --platform linux/amd64 --target experiment -t 4thwork-experiment .
docker run --rm 4thwork-experiment align-native 3 8 intersection 1
docker run --rm 4thwork-experiment align-native 3 8 difference 1
docker run --rm 4thwork-experiment align-native 5 8 difference 1
docker run --rm 4thwork-experiment align-native 10 8 intersection 1
```

Each case uses 256 identifiers per party. The binary checks every candidate
against its synthetic oracle and must emit `"verified": true` with
32 matches. Stop and inspect build or protocol errors before starting the
full matrix. The native Docker build and smoke commands are the checks
for the native binary. The Python suite checks a separate implementation.

## 4. Launch the matrix in the background

On Windows, `run-docker-experiment.cmd` is a shortcut for the build,
three native smoke checks, and a detached full matrix with two jobs.
It logs the build and smoke checks under `results/` and starts the
matrix only if they succeed.


The defaults run 30 cases per repeat: 3 participant counts, 5 input sizes
per participant and 2 queries. Each case runs in its own process. The
container returns immediately when launched with `-d`. `--jobs` controls
case concurrency, while `--threads` is the requested native worker count
passed to each primitive. A single case can also use simultaneous
protocol endpoint threads. Parallel cases can contend for CPU and memory.

PowerShell:

```powershell
$dest = (New-Item -ItemType Directory -Force results).FullName
$image = docker image inspect 4thwork-experiment --format '{{.Id}}'
docker run -d --name 4thwork-matrix --mount "type=bind,source=$dest,target=/results" -e "ALIGN_IMAGE_ID=$image" 4thwork-experiment python3 -m bench.run --parties 3 5 10 --exponents 16 17 18 19 20 --queries intersection difference --jobs 2 --threads 1 --repeats 1 --output /results/batch-01
docker logs --tail 30 4thwork-matrix
```

Bash, on the same host:

```bash
mkdir -p results
image=$(docker image inspect 4thwork-experiment --format '{{.Id}}')
docker run -d --name 4thwork-matrix --mount "type=bind,source=$(pwd)/results,target=/results" -e "ALIGN_IMAGE_ID=$image" 4thwork-experiment python3 -m bench.run --parties 3 5 10 --exponents 16 17 18 19 20 --queries intersection difference --jobs 2 --threads 1 --repeats 1 --output /results/batch-01
docker logs --tail 30 4thwork-matrix
```

Use a fresh container name and output directory for each batch. For a
paper run, record Docker resource limits, CPU model, RAM, OS, image ID and
the repository revision. Use fixed `--jobs` and `--threads` across runs.
If reporting isolated wall times, set `--jobs 1`; if reporting times with
concurrency, state the job count. Use `--repeats 3` or more for repeatability.

## 5. Read and validate the results

- `manifest.json` records the exact matrix, image identifier and concurrency.
- A case's JSON is written as soon as it passes its oracle. Its log is stored
  separately. The output directory can be inspected while jobs are running.
- `summary.json` and `metrics.csv` are written when the matrix finishes.
  A complete run has `verified = expected` and an empty `failures` object.

For each phase, `cpu_seconds` sums process CPU time across participating
threads, `wall_seconds` is elapsed time, and `tx_bytes` sums sender-side
coproto counters once across both directions. Preparation, OKVS aggregation,
the label test, the last-party test and reconstruction are reported
separately. Per-case totals sum the five consecutive phases. Synthetic
input generation is outside the measured phases. OT and VOLE setup invoked
by the backend counts in the phase that invokes it. Local coproto sockets
exercise actual protocol messages, but the resulting elapsed times do not
include physical LAN or WAN latency.

## Cryptographic configuration

The native backend uses RR22 Baxos with GF(2^128) values, weight 3,
a target OKVS bin size of 16,384, and statistical parameter 40. Both
membership tests use RR22 VOLE-OPPRF with three-choice hashing and one mask
per receiver slot. The non-membership test uses RR22 circuit PSI in
zero-payload mode (bOPPRF plus GMW equality) to obtain XOR-shared membership
bits, then runs SoftSpoken random OT with field parameter 5. The container
pins volePSI at `ec76012ed516e25d3f460af9b8680e1140a5d491`, libOTe at
`d0e499206d1d4d16c6b4ca6c0e712490e0632f80`, and checks both vendor archive
SHA-256 digests. The reference and native implementations follow the
protocol's separate-share reconstruction. Experiments use synthetic inputs.

Sources:

- [PUPSI pinned RR22 container and dependency manifest](https://github.com/mpc-anon/PUPSI/blob/main/native/rr22/manifest.json)
- [Dong et al., CCS 2025 implementation details](https://eprint.iacr.org/2025/640)
- [RR22 construction](https://eprint.iacr.org/2022/320)
- [volePSI](https://github.com/Visa-Research/volepsi) and [libOTe](https://github.com/osu-crypto/libOTe)
