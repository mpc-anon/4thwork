#include "volePSI/Paxos.h"
#include "coproto/Socket/AsioSocket.h"
#include "volePSI/RsCpsi.h"
#include "volePSI/RsOpprf.h"
#include "volePSI/SimpleIndex.h"
#include "libOTe/TwoChooseOne/SoftSpokenOT/SoftSpokenShOtExt.h"
#include <algorithm>
#include <array>
#include <chrono>
#include <cstring>
#include <ctime>
#include <future>
#include <iomanip>
#include <iostream>
#include <optional>
#include <stdexcept>
#include <string>
#include <thread>
#include <string_view>
#include <vector>

namespace {
using oc::block;
using oc::u64;
using oc::u8;
using Blocks = std::vector<block>;
using Clock = std::chrono::steady_clock;
using coproto::LocalAsyncSocket;
using volePSI::Socket;
constexpr u64 ssp = 40;
constexpr u64 rotFieldBits = 5;
constexpr u64 baxosBinSize = 1 << 14;

struct Metrics {
    double wall = 0, cpu = 0;
    u64 bytes = 0;
    void print() const {
        std::cout << "{\"wall_seconds\":" << wall << ",\"cpu_seconds\":" << cpu
                  << ",\"tx_bytes\":" << bytes << "}";
    }
};

template<class F> Metrics timed(F fn) {
    auto start = Clock::now();
    auto cpu = std::clock();
    auto bytes = fn();
    return {std::chrono::duration<double>(Clock::now() - start).count(),
            double(std::clock() - cpu) / CLOCKS_PER_SEC, bytes};
}


struct Link {
    std::optional<std::array<Socket, 2>> tcpSockets;
};

Link open_link(bool tcp, u64 port) {
    if (!tcp) return {};
    const auto address = std::string("127.0.0.1:") + std::to_string(port);
    auto accept = std::async(std::launch::async, [&] {
        return coproto::asioConnect(address, true);
    });
    Socket client;
    for (unsigned attempt = 0;; ++attempt) {
        try {
            client = coproto::asioConnect(address, false);
            break;
        } catch (...) {
            if (attempt == 499) throw;
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
    }
    return {std::array<Socket, 2>{accept.get(), std::move(client)}};
}

template<class Left, class Right> u64 communicate(Link& link, Left left, Right right) {
    auto run = [](auto& channel, auto& task) {
        try {
            task(channel);
            macoro::sync_wait(channel.flush());
        } catch (...) {
            try { macoro::sync_wait(channel.close()); } catch (...) {}
            throw;
        }
    };
    auto exchange = [&](auto& sockets) {
        auto sent = [&] { return sockets[0].bytesSent() + sockets[1].bytesSent(); };
        const auto before = sent();
        auto peer = std::async(std::launch::async, [&] { run(sockets[1], right); });
        run(sockets[0], left);
        peer.get();
        return sent() - before;
    };
    if (link.tcpSockets) return exchange(*link.tcpSockets);
    auto local = LocalAsyncSocket::makePair();
    return exchange(local);
}

template<class T> u64 wire(Link& link, const T& outgoing, T& incoming, bool reverse = false) {
    auto send = [&](Socket& socket) { macoro::sync_wait(socket.send(outgoing)); };
    auto receive = [&](Socket& socket) { macoro::sync_wait(socket.recv(incoming)); };
    return reverse ? communicate(link, receive, send) : communicate(link, send, receive);
}

struct Predicate {
    Blocks receiver;
    Blocks sender;
    std::vector<u64> mapping;
    u64 bytes = 0;
};

// Assign independent masks to the receiver's cuckoo slots. The sender
// programs each key under each simple-hash choice using RR22 bOPPRF.
Predicate membership(Link& link, Blocks& keys, Blocks& queries, u64 threads) {
    Predicate output;
    output.mapping.resize(queries.size());
    output.bytes = communicate(link,
        [&](Socket& c) {
            oc::PRNG rng(oc::sysRandomSeed());
            auto seed = rng.get<block>();
            oc::CuckooIndex<> table;
            table.init(queries.size(), ssp, 0, 3);
            table.insert(queries, seed);
            auto width = table.mBins.size();
            Blocks encoded(width);
            std::array<oc::AES, 3> domain;
            for (u64 h = 0; h < 3; ++h) domain[h].setKey(seed ^ block(89, h));
            for (u64 b = 0; b < width; ++b) {
                auto& slot = table.mBins[b];
                if (slot.isEmpty()) encoded[b] = rng.get<block>();
                else {
                    auto j = slot.idx();
                    output.mapping[j] = b;
                    encoded[b] = domain[slot.hashIdx()].hashBlock(queries[j]);
                }
            }
            output.receiver.resize(width);
            macoro::sync_wait(c.send(seed));
            volePSI::RsOpprfReceiver primitive;
            macoro::sync_wait(primitive.receive(3 * keys.size(), encoded,
                output.receiver, rng, threads, c));
        },
        [&](Socket& c) {
            oc::PRNG rng(oc::sysRandomSeed());
            block seed;
            macoro::sync_wait(c.recv(seed));
            auto width = oc::CuckooIndex<>::selectParams(queries.size(), ssp, 0, 3).numBins();
            volePSI::SimpleIndex table;
            table.init(width, keys.size(), ssp, 3);
            table.insertItems(keys, seed);
            std::array<oc::AES, 3> domain;
            for (u64 h = 0; h < 3; ++h) domain[h].setKey(seed ^ block(89, h));
            Blocks programmed(3 * keys.size()), values(programmed.size());
            output.sender.resize(width);
            rng.get(output.sender.data(), width);
            u64 pos = 0;
            for (u64 b = 0; b < width; ++b) {
                for (u64 k = 0; k < table.mBinSizes[b]; ++k) {
                    auto entry = table.mBins[b][k];
                    programmed[pos] = domain[entry.hashIdx()].hashBlock(keys[entry.idx()]);
                    values[pos++] = output.sender[b];
                }
            }
            for (; pos < programmed.size(); ++pos) {
                programmed[pos] = rng.get<block>();
                values[pos] = rng.get<block>();
            }
            volePSI::RsOpprfSender primitive;
            macoro::sync_wait(primitive.send(width, programmed, values, rng, threads, c));
        });
    return output;
}

// RsCpsi without payloads implements bssPMT. Matching Boolean shares select
// the same random OT block exactly when the original membership bit is zero.
Predicate absence(Link& link, Blocks& keys, Blocks& queries, u64 threads) {
    Predicate output;
    output.bytes = communicate(link,
        [&](Socket& c) {
            oc::PRNG rng(oc::sysRandomSeed());
            volePSI::RsCpsiReceiver primitive;
            volePSI::RsCpsiReceiver::Sharing share;
            primitive.init(keys.size(), queries.size(), 0, ssp, rng.get<block>(), threads);
            macoro::sync_wait(primitive.receive(queries, share, c));
            oc::SoftSpokenShOtReceiver<> rot;
            rot.init(rotFieldBits, true, threads);
            oc::AlignedVector<block> selected(share.mFlagBits.size());
            macoro::sync_wait(rot.receive(share.mFlagBits, selected, rng, c));
            output.receiver.assign(selected.begin(), selected.end());
            output.mapping = std::move(share.mMapping);
        },
        [&](Socket& c) {
            oc::PRNG rng(oc::sysRandomSeed());
            volePSI::RsCpsiSender primitive;
            volePSI::RsCpsiSender::Sharing share;
            primitive.init(keys.size(), queries.size(), 0, ssp, rng.get<block>(), threads);
            oc::Matrix<u8> noPayload(keys.size(), 0);
            macoro::sync_wait(primitive.send(keys, noPayload, share, c));
            oc::SoftSpokenShOtSender<> rot;
            rot.init(rotFieldBits, true, threads);
            oc::AlignedVector<std::array<block, 2>> pairs(share.mFlagBits.size());
            macoro::sync_wait(rot.send(pairs, rng, c));
            output.sender.resize(pairs.size());
            for (u64 i = 0; i < pairs.size(); ++i)
                output.sender[i] = pairs[i][share.mFlagBits[i]];
        });
    return output;
}

Blocks input(u64 party, u64 parties, u64 n) {
    Blocks out(n);
    for (u64 i = 0; i < n; ++i) {
        // Domain 1 is in every set. Domain 2 is in every set except the last.
        u64 domain = i < n / 8 ? 1 : (i < n / 4 && party + 1 < parties ? 2 : 3 + party);
        out[i] = block(domain, i);
    }
    return out;
}
} // namespace

int main(int argc, char** argv) {
    try {
        if (argc != 5 && argc != 7)
            throw std::invalid_argument("usage: align-native parties exponent query threads [tcp base-port]");
        u64 parties = std::stoull(argv[1]), exponent = std::stoull(argv[2]);
        std::string_view query(argv[3]);
        u64 threads = std::stoull(argv[4]);
        if (parties < 3 || parties > 10 || exponent < 4 || exponent > 20 ||
            threads == 0 || (query != "intersection" && query != "difference"))
            throw std::invalid_argument("invalid case configuration");
        u64 n = u64(1) << exponent;
        bool difference = query == "difference";
        const bool tcp = argc == 7;
        u64 nextPort = 0;
        if (tcp) {
            if (std::string_view(argv[5]) != "tcp") throw std::invalid_argument("unknown transport");
            nextPort = std::stoull(argv[6]);
            if (nextPort < 1024 || nextPort > 65535 - 2 * parties)
                throw std::invalid_argument("invalid base port");
        }

        auto x1 = input(0, parties, n), x2 = input(1, parties, n);
        auto xm = input(parties - 1, parties, n);
        std::vector<Blocks> helpers;
        for (u64 i = 2; i + 1 < parties; ++i) helpers.push_back(input(i, parties, n));
        oc::PRNG leader(oc::sysRandomSeed()), pivot(oc::sysRandomSeed());
        volePSI::Baxos store;
        Blocks labels(n), pivotEncoding;
        std::vector<block> helperSeeds(parties - 3);

        // Keep one full-duplex connection per pair across all measured phases.
        const auto setupStart = Clock::now();
        std::vector<Link> leaderLinks, pivotLinks;
        for (u64 i = 1; i < parties; ++i) leaderLinks.push_back(open_link(tcp, nextPort++));
        for (u64 i = 0; i < parties - 3; ++i) pivotLinks.push_back(open_link(tcp, nextPort++));
        const auto connections = tcp ? leaderLinks.size() + pivotLinks.size() : 0;
        const auto connectWall = tcp ? std::chrono::duration<double>(Clock::now() - setupStart).count() : 0.0;

        auto offline = timed([&] {
            store.init(n, std::min(n, baxosBinSize), 3, ssp, volePSI::PaxosParam::GF128,
                       leader.get<block>());
            leader.get(labels.data(), n);
            Blocks mask(store.size());
            store.solve<block>(x1, labels, mask, &leader, threads);
            Blocks expanded(mask.size());
            u64 bytes = 0;
            for (u64 i = 0; i < helperSeeds.size(); ++i) {
                auto& seed = helperSeeds[i];
                auto outgoing = leader.get<block>();
                oc::PRNG expander(outgoing);
                expander.get(expanded.data(), expanded.size());
                for (u64 j = 0; j < mask.size(); ++j) mask[j] ^= expanded[j];
                bytes += wire(leaderLinks[i + 1], outgoing, seed);
            }
            pivotEncoding.resize(store.size());
            return bytes + wire(leaderLinks.front(), mask, pivotEncoding);
        });

        Blocks alignedLabels(n);
        auto aggregation = timed([&] {
            Blocks decoded(n), aggregate(store.size());
            store.decode<block>(x2, decoded, pivotEncoding, threads);
            store.solve<block>(x2, decoded, aggregate, &pivot, threads);
            pivotEncoding.clear();
            pivotEncoding.shrink_to_fit();
            u64 bytes = 0;
            for (u64 i = 0; i < helperSeeds.size(); ++i) {
                auto& xi = helpers[i];
                oc::PRNG randomness(oc::sysRandomSeed()), expander(helperSeeds[i]);
                Blocks encoding(store.size()), refreshed(store.size()), received(store.size());
                expander.get(encoding.data(), encoding.size());
                store.decode<block>(xi, decoded, encoding, threads);
                store.solve<block>(xi, decoded, refreshed, &randomness, threads);
                bytes += wire(pivotLinks[i], refreshed, received, true);
                for (u64 j = 0; j < aggregate.size(); ++j) aggregate[j] ^= received[j];
            }
            store.decode<block>(x2, alignedLabels, aggregate, threads);
            return bytes;
        });

        Predicate label, last;
        auto labelCost = timed([&] { label = membership(leaderLinks.front(), alignedLabels, labels, threads); return label.bytes; });
        auto lastCost = timed([&] {
            last = difference ? absence(leaderLinks.back(), xm, x1, threads)
                              : membership(leaderLinks.back(), xm, x1, threads);
            return last.bytes;
        });
        u64 matches = 0;
        auto reconstruction = timed([&] {
            Blocks labelRemote(label.sender.size()), lastRemote(last.sender.size());
            u64 bytes = wire(leaderLinks.front(), label.sender, labelRemote, true)
                      + wire(leaderLinks.back(), last.sender, lastRemote, true);
            for (u64 i = 0; i < n; ++i) {
                auto j = label.mapping[i], k = last.mapping[i];
                auto combined = label.receiver[j] ^ labelRemote[j] ^ last.receiver[k] ^ lastRemote[k];
                bool actual = combined == oc::ZeroBlock;
                bool expected = difference ? (i >= n / 8 && i < n / 4) : i < n / 8;
                if (actual != expected) throw std::runtime_error("result differs from synthetic oracle");
                matches += actual;
            }
            return bytes;
        });

        std::cout << std::setprecision(10) << "{\"backend\":\"rr22-softspoken\",\"parties\":"
                  << parties << ",\"exponent\":" << exponent << ",\"query\":\"" << query
                  << "\",\"threads\":" << threads << ",\"verified\":true,\"matches\":" << matches
                  << ",\"transport\":\"" << (tcp ? "tcp-loopback" : "coproto-in-process") << "\""
                  << ",\"connection_count\":" << connections
                  << ",\"connection_wall_seconds\":" << connectWall
                  << ",\"phases\":{\"offline\":";
        offline.print();
        std::cout << ",\"okvs_aggregation\":"; aggregation.print();
        std::cout << ",\"label_membership\":"; labelCost.print();
        std::cout << ",\"last_party_test\":"; lastCost.print();
        std::cout << ",\"reconstruction\":"; reconstruction.print();
        std::cout << "}}\n";
        return 0;
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
