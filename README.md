# Multi-party sample alignment

Research implementation of the two queries in the alignment manuscript.
Given input sets `X1, ..., Xm`, with `m >= 3`, party `P1` reconstructs one of:

- **Intersection:** the intersection of all input sets.
- **Asymmetric difference:** the intersection of `X1, ..., X(m-1)` with
  the elements in `Xm` removed.

## Docker reproduction and large-set experiments

See [Docker reproduction](REPRODUCE.md) for build commands, the native
smoke tests, and a detached 30-case benchmark matrix covering 3, 5, and
10 parties with 2^16 through 2^20 identifiers per party.

## Quick start

Use Python 3.10 or later.

```sh
python -m pip install -r requirements.txt
python -m align --input examples/three-parties.json --query intersection
python -m align --input examples/three-parties.json --query difference
python -m unittest discover -s tests -v
```

The example returns `["bao"]` for intersection and `["alice"]` for
asymmetric difference. The input file is a JSON array with one array of
strings per party. Input order from the first party is preserved and
duplicate records within a party are treated as one record. Each local
party receives its own input and communicates through private socket
pairs. The CLI reports offline and online bytes sent across those links,
including the frame headers. These counts describe this reference
implementation. They are not performance results.

## Protocol and code

| File | Responsibility |
|---|---|
| `align/protocol.py` | Offline label encoding, seed distribution, online re-encoding, predicate tests, and result reconstruction |
| `align/okvs.py` | Dense linear OKVS over binary coefficients, with 128-bit values |
| `align/primitives.py` | Cuckoo-batched DH-OPPRF, GMW secret-shared equality, batch ssPMT, and DH-based ROT |
| `align/channel.py` | Framed messages and byte accounting |
| `tests/test_protocol.py` | Primitive checks and both queries against a cleartext oracle |

For bOPPRF, the receiver packs distinct queries into a padded stashless
cuckoo table. The sender programs each key in up to three slots. A blinded
DH evaluation gives the receiver a per-slot lookup key. The sender
encodes the programmed values in an OKVS with pseudorandom pads. Decoding
an unprogrammed key has no explicit match flag. Batch ssPMT combines this
bOPPRF with GMW secret-shared equality. The difference branch uses the
resulting shares as the two selectors for its ROT-based zero-sharing
step. The field has characteristic two, so addition and subtraction
both use XOR.

This version is intended for small synthetic inputs on one machine.
The sender programs at most three entries per key per invocation, but
the dense OKVS solver and public-key base OT are reference
implementations. Their runtimes should not be equated with those
of the VOLE/OKVS and SoftSpokenOT implementations in Dong et al.
The next performance integration points are RR22 Baxos/Paxos
for linear XOR-compatible encodings, VOLE-backed bOPPRF, and
SoftSpokenOT from libOTe. Socket pairs are local transport for this
prototype.

## Privacy scope

The code follows the manuscript's separate-share reconstruction.
Because `P1` receives separate vectors from `P2` and `Pm`, its view
allows it to test the two component predicates individually. This
prototype therefore does not realize the manuscript's output-only ideal
functionality. Use synthetic inputs. The DH backend is a semi-honest
reference construction and has not received a cryptographic audit.

## References

- [PUPSI artifact layout](https://github.com/mpc-anon/PUPSI)
- [Dong et al., Multi-Party Private Set Operations from Predicative Zero-Sharing, CCS 2025](https://eprint.iacr.org/2025/640)
- [Chou and Orlandi, The Simplest Protocol for Oblivious Transfer](https://eprint.iacr.org/2015/267)
- [Raghuraman and Rindal, Blazing Fast PSI from Improved OKVS and Subfield VOLE](https://eprint.iacr.org/2022/320)
- [volePSI](https://github.com/Visa-Research/volepsi) and [libOTe](https://github.com/osu-crypto/libOTe)
