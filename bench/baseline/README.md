# Initial native benchmark

All 30 cases passed the synthetic correctness oracle. Each case ran once on Docker Desktop using Linux containers (WSL 2, x86-64, 16 logical CPUs visible), with two concurrent cases and one requested native worker per invocation. Wall times reflect this concurrent batch. The manifest records the image ID. Communication is counted at coproto endpoints on a single host.

- [Phase and total measurements](metrics.csv)
- [Run configuration](manifest.json)
- [Three native smoke checks](smoke.json)
