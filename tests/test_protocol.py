import random
import socket
import unittest
from concurrent.futures import ThreadPoolExecutor

from align.channel import Channel
from align.okvs import LinearOkvs, xor_vectors
from align.primitives import opprf_receive, opprf_send, rot_receive, rot_send, sspmt_receive, sspmt_send
from align.protocol import Query, run_local


def exercise(sender, receiver):
    sockets = socket.socketpair()
    left, right = [Channel(sock) for sock in sockets]
    try:
        with ThreadPoolExecutor(max_workers=2) as pool:
            send = pool.submit(sender, left)
            receive = pool.submit(receiver, right)
            return send.result(timeout=45), receive.result(timeout=45)
    finally:
        left.close()
        right.close()


class PrimitiveTests(unittest.TestCase):
    def test_okvs_decoding_commutes_with_xor(self):
        okvs = LinearOkvs(100, bytes(range(16)))
        first = okvs.encode({b"shared": 41, b"x": 7})
        second = okvs.encode({b"shared": 13, b"y": 6})
        aggregate = xor_vectors(first, second)
        self.assertEqual(okvs.decode(aggregate, b"shared"), 41 ^ 13)
        for key in (b"x", b"y", b"not programmed"):
            self.assertEqual(okvs.decode(aggregate, key),
                             okvs.decode(first, key) ^ okvs.decode(second, key))

    def test_rot_selects_only_receiver_choice(self):
        choices = [0, 1, 1, 0, 1]
        pairs, output = exercise(lambda ch: rot_send(ch, len(choices)),
                                 lambda ch: rot_receive(ch, choices))
        self.assertEqual(output, [pair[c] for pair, c in zip(pairs, choices, strict=True)])

    def test_opprf_programming_is_per_slot(self):
        queries = [b"red", b"green", b"blue"]
        keys = [b"blue", b"red", b"yellow"]
        sender, (receiver, slots) = exercise(
            lambda ch: opprf_send(ch, keys, 3 * len(queries) + 1),
            lambda ch: opprf_receive(ch, queries, len(keys)),
        )
        self.assertEqual([sender[i] == receiver[i] for i in slots], [True, False, True])

    def test_sspmt_returns_xor_shares(self):
        queries = [b"green", b"blue", b"yellow"]
        keys = [b"blue", b"red"]
        sender, (receiver, slots) = exercise(
            lambda ch: sspmt_send(ch, keys, 3 * len(queries) + 1),
            lambda ch: sspmt_receive(ch, queries, len(keys)),
        )
        self.assertEqual([sender[i] ^ receiver[i] for i in slots], [0, 1, 0])


class AlignmentTests(unittest.TestCase):
    def test_both_queries_match_oracle(self):
        rng = random.Random(37)
        cases = [
            [["alice", "bao", "chen", "alice"], ["alice", "bao"], ["bao", "chen"]],
            [[], ["a"], ["a"]],
            [["a"], [], []],
            [["a"], ["a"], []],
            [["a"], ["a"], ["a"], ["a"], ["a"]],
            [["a", "b"], ["a", "b"], ["b"], ["a"]],
        ]
        for count in (3, 4, 5):
            cases.append([[str(v) for v in rng.sample(range(12), n)]
                          for n in [rng.randrange(1, 6) for _ in range(count)]])
        for sets in cases:
            shared = set.intersection(*(set(inputs) for inputs in sets[:-1]))
            for query in Query:
                with self.subTest(sets=sets, query=query):
                    expected = (shared & set(sets[-1]) if query is Query.INTERSECTION
                                else shared - set(sets[-1]))
                    result = run_local(sets, query)
                    self.assertEqual(result.output,
                                     [v for v in dict.fromkeys(sets[0]) if v in expected])
                    self.assertGreater(result.bytes_sent, result.offline_bytes)
                    self.assertGreater(result.offline_bytes, 0)

    def test_small_batches_at_three_five_and_ten_parties(self):
        for count in (3, 5, 10):
            sets = [
                ["all", "prefix-only", "receiver-only", "partial"]
                + [f"receiver-{j}" for j in range(4)]
            ]
            for i in range(1, count - 1):
                local = ["all", "prefix-only"] + [f"party-{i}-{j}" for j in range(6)]
                if i < count - 2:
                    local[2] = "partial"
                sets.append(local)
            sets.append(["all", "partial"] + [f"last-{j}" for j in range(6)])

            for query, expected in (
                (Query.INTERSECTION, ["all"]),
                (Query.DIFFERENCE, ["prefix-only"]),
            ):
                with self.subTest(parties=count, query=query.value):
                    result = run_local(sets, query)
                    self.assertEqual(result.output, expected)
                    self.assertGreater(result.bytes_sent, result.offline_bytes)
                    self.assertGreater(result.offline_bytes, 0)

    def test_rejects_invalid_input(self):
        with self.assertRaises(ValueError):
            run_local([["a"], ["a"]], Query.INTERSECTION)
        with self.assertRaises(ValueError):
            run_local([["a"], [4], ["a"]], Query.DIFFERENCE)


if __name__ == "__main__":
    unittest.main()
