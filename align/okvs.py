"""Small-instance dense linear OKVS with common public decoding rows."""

from dataclasses import dataclass
from hashlib import shake_256
from secrets import token_bytes

BLOCK = 16


@dataclass(frozen=True)
class LinearOkvs:
    cells: int
    seed: bytes

    def row(self, key: bytes) -> int:
        digest = shake_256(b"4thwork/okvs/row/" + self.seed + key)
        return int.from_bytes(digest.digest((self.cells + 7) // 8), "little") & (
            (1 << self.cells) - 1
        )

    def encode(self, entries: dict[bytes, int]) -> list[int]:
        if len(entries) > self.cells:
            raise ValueError("too many OKVS keys")
        # Row-echelon form over GF(2). Payloads are GF(2^128) elements,
        # and only addition (XOR) is needed.
        pivots: dict[int, tuple[int, int]] = {}
        for key, value in entries.items():
            row = self.row(key)
            while row:
                column = row.bit_length() - 1
                if column not in pivots:
                    pivots[column] = row, value
                    break
                prior_row, prior_value = pivots[column]
                row ^= prior_row
                value ^= prior_value
            if not row:
                raise ValueError("rank-deficient OKVS with public seed")
        cells = unpack_blocks(token_bytes(self.cells * BLOCK))
        for column, (row, value) in sorted(pivots.items()):
            cells[column] = value ^ self.evaluate(cells, row ^ (1 << column))
        return cells

    def decode(self, cells: list[int], key: bytes) -> int:
        if len(cells) != self.cells:
            raise ValueError("OKVS representation length mismatch")
        return self.evaluate(cells, self.row(key))

    @staticmethod
    def evaluate(cells: list[int], row: int) -> int:
        value = 0
        while row:
            low = row & -row
            value ^= cells[low.bit_length() - 1]
            row ^= low
        return value

    def expand(self, seed: bytes) -> list[int]:
        output = shake_256(b"4thwork/okvs/seed/" + self.seed + seed)
        return unpack_blocks(output.digest(self.cells * BLOCK))


def unpack_blocks(data: bytes) -> list[int]:
    if len(data) % BLOCK:
        raise ValueError("unaligned field vector")
    return [int.from_bytes(data[i:i + BLOCK], "big") for i in range(0, len(data), BLOCK)]


def pack_blocks(values: list[int]) -> bytes:
    return b"".join(value.to_bytes(BLOCK, "big") for value in values)


def xor_vectors(left: list[int], right: list[int]) -> list[int]:
    return [a ^ b for a, b in zip(left, right, strict=True)]
