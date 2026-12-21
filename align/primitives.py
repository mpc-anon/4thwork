"""DH-based reference ROT, batched OPPRF, and GMW secret-shared equality."""

from hashlib import sha256, sha512
from secrets import randbelow, token_bytes

from nacl.bindings import (
    crypto_core_ed25519_add as point_add,
    crypto_core_ed25519_is_valid_point as valid_point,
    crypto_core_ed25519_scalar_invert as scalar_inverse,
    crypto_core_ed25519_sub as point_sub,
    crypto_scalarmult_ed25519_base_noclamp as base_mul,
    crypto_scalarmult_ed25519_noclamp as point_mul,
)

from .channel import Channel
from .okvs import BLOCK, LinearOkvs, pack_blocks, unpack_blocks

_POINT = 32
_OKVS_SLACK = 96
_ORDER = 2**252 + 27742317777372353535851937790883648493


def _scalar() -> bytes:
    return (1 + randbelow(_ORDER - 1)).to_bytes(32, "little")


def _random_block() -> int:
    return int.from_bytes(token_bytes(BLOCK), "big")


def _block(domain: bytes, data: bytes) -> int:
    return int.from_bytes(sha256(domain + data).digest()[:BLOCK], "big")


def _point(slot: int, key: bytes) -> bytes:
    # Rejection sample a canonical compressed prime-subgroup point.
    # Multiplying a public scalar hash by the base would expose its log.
    prefix = b"4thwork/opprf/key/" + slot.to_bytes(8, "big") + key
    for counter in range(1 << 32):
        point = sha512(prefix + counter.to_bytes(4, "big")).digest()[:_POINT]
        if valid_point(point):
            return point
    raise ValueError("hash-to-group rejection limit")


def _chunks(data: bytes, width: int):
    return (data[i:i + width] for i in range(0, len(data), width))


def _rot_key(shared: bytes, slot: int, choice: int, a: bytes, b: bytes) -> int:
    prefix = b"4thwork/rot/" + slot.to_bytes(8, "big") + bytes([choice])
    return _block(prefix, a + b + shared)


def rot_send(channel: Channel, count: int) -> list[tuple[int, int]]:
    """Sender's two random blocks per ROT instance."""
    scalar = _scalar()
    a = base_mul(scalar)
    channel.send(a)
    data = channel.receive(count * _POINT)
    pairs = []
    for i, b in enumerate(_chunks(data, _POINT)):
        shared0 = point_mul(scalar, b)
        shared1 = point_mul(scalar, point_sub(b, a))
        pairs.append((_rot_key(shared0, i, 0, a, b), _rot_key(shared1, i, 1, a, b)))
    return pairs


def rot_receive(channel: Channel, choices: list[int]) -> list[int]:
    """Receiver's selected random block per ROT instance."""
    if any(choice not in (0, 1) for choice in choices):
        raise ValueError("ROT expects bit choices")
    a = channel.receive(_POINT)
    scalars = [_scalar() for _ in choices]
    points = [base_mul(scalar) for scalar in scalars]
    blinded = [
        point_add(point, a) if choice else point
        for point, choice in zip(points, choices, strict=True)
    ]
    channel.send(b"".join(blinded))
    return [
        _rot_key(point_mul(scalar, a), i, choice, a, b)
        for i, (scalar, choice, b) in enumerate(zip(scalars, choices, blinded, strict=True))
    ]


def _positions(key: bytes, salt: bytes, slots: int) -> tuple[int, ...]:
    digest = sha256(b"4thwork/cuckoo/" + salt + key).digest()
    return tuple(dict.fromkeys(int.from_bytes(digest[i:i + 8], "big") % slots
                               for i in (0, 8, 16)))


def _cuckoo(keys: list[bytes]) -> tuple[bytes, list[bytes], list[int]]:
    if len(keys) != len(set(keys)):
        raise ValueError("duplicate receiver keys")
    slots = 3 * len(keys) + 1
    for _ in range(32):
        salt = token_bytes(16)
        table: list[bytes | None] = [None] * slots
        for key in keys:
            visitor, previous = key, -1
            for _ in range(max(16, 4 * slots)):
                candidates = _positions(visitor, salt, slots)
                empty = next((i for i in candidates if table[i] is None), None)
                if empty is not None:
                    table[empty] = visitor
                    break
                remaining = [i for i in candidates if i != previous] or list(candidates)
                selected = remaining[randbelow(len(remaining))]
                visitor, table[selected] = table[selected], visitor
                previous = selected
            else:
                break
        else:
            filled = [key if key is not None else b"\xff" + token_bytes(32) for key in table]
            location = {key: i for i, key in enumerate(filled)}
            return salt, filled, [location[key] for key in keys]
    raise ValueError("failed to construct stashless cuckoo table")


def _tag(point: bytes) -> bytes:
    return sha256(b"4thwork/opprf/tag/" + point).digest()


def opprf_send(channel: Channel, keys: list[bytes], slots: int) -> list[int]:
    """Program a fresh random common value for all sender keys in each slot."""
    if len(keys) != len(set(keys)):
        raise ValueError("duplicate sender keys")
    salt = channel.receive(16)
    blinded = channel.receive(slots * _POINT)
    scalar = _scalar()
    channel.send(b"".join(point_mul(scalar, p) for p in _chunks(blinded, _POINT)))
    targets = [_random_block() for _ in range(slots)]
    programmed = {}
    for key in keys:
        for slot in _positions(key, salt, slots):
            evaluated = point_mul(scalar, _point(slot, key))
            tag = _tag(evaluated)
            if tag in programmed:
                raise ValueError("OPPRF key tag collision")
            programmed[tag] = targets[slot] ^ _block(b"4thwork/opprf/pad/", evaluated)
    capacity = 3 * len(keys)
    while len(programmed) < capacity:
        dummy = token_bytes(_POINT)
        if dummy not in programmed:
            programmed[dummy] = _random_block()
    seed = token_bytes(16)
    okvs = LinearOkvs(capacity + _OKVS_SLACK, seed)
    channel.send(seed + pack_blocks(okvs.encode(programmed)))
    return targets


def opprf_receive(
    channel: Channel, keys: list[bytes], sender_size: int
) -> tuple[list[int], list[int]]:
    salt, table, positions = _cuckoo(keys)
    scalars = [_scalar() for _ in table]
    blinds = [point_mul(r, _point(slot, key))
              for slot, (r, key) in enumerate(zip(scalars, table, strict=True))]
    channel.send(salt)
    channel.send(b"".join(blinds))
    raw = channel.receive(len(table) * _POINT)
    cells = 3 * sender_size + _OKVS_SLACK
    programmed = channel.receive(16 + cells * BLOCK)
    okvs = LinearOkvs(cells, programmed[:16])
    representation = unpack_blocks(programmed[16:])
    output = []
    for r, response in zip(scalars, _chunks(raw, _POINT), strict=True):
        evaluated = point_mul(scalar_inverse(r), response)
        masked = okvs.decode(representation, _tag(evaluated))
        output.append(masked ^ _block(b"4thwork/opprf/pad/", evaluated))
    return output, positions


def _ot_product_send(channel: Channel, bits: list[int]) -> list[int]:
    masks = []
    messages = []
    for bit, (r0, r1) in zip(bits, rot_send(channel, len(bits)), strict=True):
        mask = randbelow(2)
        masks.append(mask)
        messages.extend((mask ^ (r0 & 1), mask ^ bit ^ (r1 & 1)))
    channel.send(bytes(messages))
    return masks


def _ot_product_receive(channel: Channel, choices: list[int]) -> list[int]:
    keys = rot_receive(channel, choices)
    messages = channel.receive(2 * len(choices))
    return [messages[2 * i + choice] ^ (keys[i] & 1)
            for i, choice in enumerate(choices)]


def _and_shares(
    channel: Channel, x: list[int], y: list[int], first: bool
) -> list[int]:
    if first:
        xy = _ot_product_send(channel, x)
        yx = _ot_product_receive(channel, y)
    else:
        xy = _ot_product_receive(channel, y)
        yx = _ot_product_send(channel, x)
    return [(a & b) ^ r ^ t for a, b, r, t in zip(x, y, xy, yx, strict=True)]


def equality_shares(channel: Channel, values: list[int], first: bool) -> list[int]:
    """XOR shares of pairwise 128-bit equality using an AND tree."""
    width = 8 * BLOCK
    flip = int(first)
    bits = [((value >> j) & 1) ^ flip for value in values for j in range(width)]
    while width > 1:
        bits = _and_shares(channel, bits[::2], bits[1::2], first)
        width //= 2
    return bits


def sspmt_send(channel: Channel, keys: list[bytes], slots: int) -> list[int]:
    return equality_shares(channel, opprf_send(channel, keys, slots), first=True)


def sspmt_receive(
    channel: Channel, keys: list[bytes], sender_size: int
) -> tuple[list[int], list[int]]:
    values, positions = opprf_receive(channel, keys, sender_size)
    return equality_shares(channel, values, first=False), positions
