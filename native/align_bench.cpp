#include "volePSI/Paxos.h"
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
#include <stdexcept>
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

template<class Left, class Right> u64 communicate(Left left, Right right) {
    auto channels = LocalAsyncSocket::makePair();
    auto run = [](auto& channel, auto& task) {
        try {
            task(channel);
            macoro::sync_wait(channel.flush());
        } catch (...) {
            try { macoro::sync_wait(channel.close()); } catch (...) {}
            throw;
        }
    };
    auto peer = std::async(std::launch::async, [&] { run(channels[1], right); });
    run(channels[0], left);
    peer.get();
    return channels[0].bytesSent() + channels[1].bytesSent();
}

template<class T> u64 wire(const T& outgoing, T& incoming) {
    return communicate(
        [&](Socket& c) { macoro::sync_wait(c.send(outgoing)); },
        [&](Socket& c) { macoro::sync_wait(c.recv(incoming)); });
}

struct Predicate {
    Blocks receiver;
    Blocks sender;
    std::vector<u64> mapping;
    u64 bytes = 0;
};

// Assign independent masks to the receiver's cuckoo slots. The sender
// programs each key under each simple-hash choice using RR22 bOPPRF.
Predicate membership(Blocks& keys, Blocks& queries, u64 threads) {
    Predicate output;
    output.mapping.resize(queries.size());
    output.bytes = communicate(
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
Predicate absence(Blocks& keys, Blocks& queries, u64 threads) {
    Predicate output;
    output.bytes = communicate(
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
        if (argc != 5) throw std::invalid_argument("usage: align-native parties exponent query threads");
        u64 parties = std::stoull(argv[1]), exponent = std::stoull(argv[2]);
        std::string_view query(argv[3]);
        u64 threads = std::stoull(argv[4]);
        if (parties < 3 || parties > 10 || exponent < 4 || exponent > 20 ||
            threads == 0 || (query != "intersection" && query != "difference"))
            throw std::invalid_argument("invalid case configuration");
        u64 n = u64(1) << exponent;
        bool difference = query == "difference";
        auto x1 = input(0, parties, n), x2 = input(1, parties, n);
        auto xm = input(parties - 1, parties, n);
        std::vector<Blocks> helpers;
        for (u64 i = 2; i + 1 < parties; ++i) helpers.push_back(input(i, parties, n));
        oc::PRNG leader(oc::sysRandomSeed()), pivot(oc::sysRandomSeed());
        volePSI::Baxos store;
        Blocks labels(n), pivotEncoding;
        std::vector<block> helperSeeds(parties - 3);

        auto offline = timed([&] {
            store.init(n, std::min(n, baxosBinSize), 3, ssp, volePSI::PaxosParam::GF128,
                       leader.get<block>());
            leader.get(labels.data(), n);
            Blocks mask(store.size());
            store.solve<block>(x1, labels, mask, &leader, threads);
            Blocks expanded(mask.size());
            u64 bytes = 0;
            for (auto& seed : helperSeeds) {
                auto outgoing = leader.get<block>();
                oc::PRNG expander(outgoing);
                expander.get(expanded.data(), expanded.size());
                for (u64 j = 0; j < mask.size(); ++j) mask[j] ^= expanded[j];
                bytes += wire(outgoing, seed);
            }
            pivotEncoding.resize(store.size());
            return bytes + wire(mask, pivotEncoding);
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
                bytes += wire(refreshed, received);
                for (u64 j = 0; j < aggregate.size(); ++j) aggregate[j] ^= received[j];
            }
            store.decode<block>(x2, alignedLabels, aggregate, threads);
            return bytes;
        });

        Predicate label, last;
        auto labelCost = timed([&] { label = membership(alignedLabels, labels, threads); return label.bytes; });
        auto lastCost = timed([&] {
            last = difference ? absence(xm, x1, threads) : membership(xm, x1, threads);
            return last.bytes;
        });
        u64 matches = 0;
        auto reconstruction = timed([&] {
            Blocks labelRemote(label.sender.size()), lastRemote(last.sender.size());
            u64 bytes = wire(label.sender, labelRemote) + wire(last.sender, lastRemote);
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
