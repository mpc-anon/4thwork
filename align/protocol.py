"""One execution of the manuscript's offline and online message flow."""

import socket
from concurrent.futures import ThreadPoolExecutor, as_completed
from dataclasses import dataclass
from enum import Enum
from hashlib import sha256
from secrets import token_bytes

from .channel import Channel
from .okvs import BLOCK, LinearOkvs, pack_blocks, unpack_blocks, xor_vectors
from .primitives import opprf_receive, opprf_send, rot_receive, rot_send, sspmt_receive, sspmt_send


class Query(str, Enum):
    INTERSECTION = "intersection"
    DIFFERENCE = "difference"


@dataclass(frozen=True)
class RunResult:
    output: list[str]
    bytes_sent: int
    offline_bytes: int


def _key(value: str) -> bytes:
    return b"\x01" + sha256(value.encode("utf-8")).digest()


def _label(value: int) -> bytes:
    return b"\x02" + value.to_bytes(BLOCK, "big")


def _read_masks(channel: Channel, slots: int) -> list[int]:
    return unpack_blocks(channel.receive(slots * BLOCK))


def _party(
    index: int, items: list[str], sizes: tuple[int, ...], okvs: LinearOkvs,
    query: Query, channels: dict[int, Channel],
) -> tuple[list[str] | None, int]:
    last = len(sizes) - 1
    keys = [_key(value) for value in items]
    slots = 3 * sizes[0] + 1

    if index == 0:
        labels = unpack_blocks(token_bytes(len(items) * BLOCK))
        mask = okvs.encode(dict(zip(keys, labels, strict=True)))
        for helper in range(2, last):
            seed = token_bytes(32)
            channels[helper].send(seed)
            mask = xor_vectors(mask, okvs.expand(seed))
        channels[1].send(pack_blocks(mask))
        offline = sum(ch.sent for ch in channels.values())

        label_values, label_positions = opprf_receive(channels[1], [_label(t) for t in labels], sizes[1])
        label_masks = _read_masks(channels[1], slots)
        if query is Query.INTERSECTION:
            last_values, last_positions = opprf_receive(channels[last], keys, sizes[last])
        else:
            choices, last_positions = sspmt_receive(channels[last], keys, sizes[last])
            last_values = rot_receive(channels[last], choices)
        last_masks = _read_masks(channels[last], slots)
        output = []
        for item, i, j in zip(items, label_positions, last_positions, strict=True):
            value = label_values[i] ^ label_masks[i] ^ last_values[j] ^ last_masks[j]
            if value == 0:
                output.append(item)
        return output, offline

    if index == last:
        if query is Query.INTERSECTION:
            masks = opprf_send(channels[0], keys, slots)
        else:
            shares = sspmt_send(channels[0], keys, slots)
            masks = [pair[bit] for pair, bit in zip(rot_send(channels[0], slots), shares, strict=True)]
        channels[0].send(pack_blocks(masks))
        return None, 0

    if index == 1:
        source = _read_masks(channels[0], okvs.cells)
    else:
        source = okvs.expand(channels[0].receive(32))
    refreshed = okvs.encode({key: okvs.decode(source, key) for key in keys})
    if index != 1:
        channels[1].send(pack_blocks(refreshed))
        return None, 0

    for helper in range(2, last):
        refreshed = xor_vectors(refreshed, _read_masks(channels[helper], okvs.cells))
    decoded = list(dict.fromkeys(_label(okvs.decode(refreshed, key)) for key in keys))
    # Keep the programmed sender count public even if decoded labels collide.
    existing = set(decoded)
    while len(decoded) < sizes[1]:
        padding = b"\x03" + token_bytes(32)
        if padding not in existing:
            existing.add(padding)
            decoded.append(padding)
    masks = opprf_send(channels[0], decoded, slots)
    channels[0].send(pack_blocks(masks))
    return None, 0


def run_local(sets: list[list[str]], query: Query) -> RunResult:
    """Start one party per thread, each with its own input and socket endpoints."""
    query = Query(query)
    if len(sets) < 3:
        raise ValueError("alignment requires at least three parties")
    if any(not isinstance(items, list) or any(not isinstance(v, str) for v in items)
           for items in sets):
        raise ValueError("inputs must be an array of arrays of strings")
    inputs = [list(dict.fromkeys(items)) for items in sets]
    sizes = tuple(map(len, inputs))
    okvs = LinearOkvs(max(sizes[:-1]) + 96, token_bytes(16))
    parties: list[dict[int, Channel]] = [{} for _ in inputs]
    links = [(0, i) for i in range(1, len(inputs))]
    links.extend((1, i) for i in range(2, len(inputs) - 1))
    all_channels = []
    try:
        for a, b in links:
            left, right = socket.socketpair()
            parties[a][b], parties[b][a] = Channel(left), Channel(right)
            all_channels.extend((parties[a][b], parties[b][a]))
        with ThreadPoolExecutor(max_workers=len(inputs)) as pool:
            futures = [pool.submit(_party, i, items, sizes, okvs, query, parties[i])
                       for i, items in enumerate(inputs)]
            try:
                for task in as_completed(futures):
                    task.result()
                output, offline = futures[0].result()
                if output is None:
                    raise RuntimeError("missing receiver output")
                return RunResult(output, sum(ch.sent for ch in all_channels), offline)
            finally:
                for channel in all_channels:
                    channel.close()
                all_channels.clear()
    finally:
        for channel in all_channels:
            channel.close()
