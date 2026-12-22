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
