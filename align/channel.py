"""Length-prefixed messages over private local sockets."""

import socket
import struct

_MAX_FRAME = 64 * 1024 * 1024


class Channel:
    def __init__(self, sock: socket.socket):
        self.sock = sock
        self.sock.settimeout(120)
        self.sent = 0

    def send(self, payload: bytes) -> None:
        if len(payload) > _MAX_FRAME:
            raise ValueError("frame exceeds the prototype size limit")
        header = struct.pack("!I", len(payload))
        self.sock.sendall(header + payload)
        self.sent += len(header) + len(payload)

    def receive(self, expected: int | None = None) -> bytes:
        size = struct.unpack("!I", self._read(4))[0]
        if size > _MAX_FRAME or (expected is not None and size != expected):
            raise ValueError("unexpected frame length")
        return self._read(size)

    def _read(self, count: int) -> bytes:
        payload = bytearray()
        while len(payload) < count:
            part = self.sock.recv(count - len(payload))
            if not part:
                raise EOFError("peer closed its channel")
            payload.extend(part)
        return bytes(payload)

    def close(self) -> None:
        try:
            self.sock.shutdown(socket.SHUT_RDWR)
        except OSError:
            pass
        self.sock.close()
