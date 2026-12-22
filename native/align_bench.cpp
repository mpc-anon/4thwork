#include "volePSI/Paxos.h"
#include "coproto/Socket/AsioSocket.h"
#include "volePSI/RsCpsi.h"
#include "volePSI/RsOpprf.h"
#include "volePSI/SimpleIndex.h"
#include "libOTe/TwoChooseOne/SoftSpokenOT/SoftSpokenShOtExt.h"
#include <algorithm>
#include <array>
#include <bit>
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

Socket connect_party(u64 host, u64 port, bool server) {
    const auto address = "127.0.0." + std::to_string(host) + ":" + std::to_string(port);
    if (server) return coproto::asioConnect(address, true);
    for (unsigned attempt = 0;; ++attempt) {
        try {
            return coproto::asioConnect(address, false);
        } catch (...) {
            if (attempt == 499) throw;
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
    }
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
void membership_receiver(Socket& c, u64 keyCount, Blocks& queries, u64 threads, Predicate& output,
                         const block* preparedSeed = nullptr) {
    oc::PRNG rng(oc::sysRandomSeed());
    auto seed = preparedSeed ? *preparedSeed : rng.get<block>();
    oc::CuckooIndex<> table;
    output.mapping.resize(queries.size());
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
    macoro::sync_wait(primitive.receive(3 * keyCount, encoded,
        output.receiver, rng, threads, c));
}

void membership_sender(Socket& c, Blocks& keys, u64 queryCount, u64 threads, Predicate& output,
                       const Blocks* preparedMasks = nullptr) {
    oc::PRNG rng(oc::sysRandomSeed());
    block seed;
    macoro::sync_wait(c.recv(seed));
    auto width = oc::CuckooIndex<>::selectParams(queryCount, ssp, 0, 3).numBins();
    volePSI::SimpleIndex table;
    table.init(width, keys.size(), ssp, 3);
    table.insertItems(keys, seed);
    std::array<oc::AES, 3> domain;
    for (u64 h = 0; h < 3; ++h) domain[h].setKey(seed ^ block(89, h));
    Blocks programmed(3 * keys.size()), values(programmed.size());
    output.sender.resize(width);
    if (preparedMasks) {
        if (preparedMasks->size() != width) throw std::runtime_error("incorrect preprocessed mask count");
        std::copy(preparedMasks->begin(), preparedMasks->end(), output.sender.begin());
    } else {
        rng.get(output.sender.data(), width);
    }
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
}

Predicate membership(Link& link, Blocks& keys, Blocks& queries, u64 threads) {
    Predicate output;
    output.bytes = communicate(link,
        [&](Socket& c) { membership_receiver(c, keys.size(), queries, threads, output); },
        [&](Socket& c) { membership_sender(c, keys, queries.size(), threads, output); });
    return output;
}

// RsCpsi without payloads implements bssPMT. Matching Boolean shares select
// the same random OT block exactly when the original membership bit is zero.
struct MatchProfile {
    std::array<Clock::time_point, 5> times;
    std::array<u64, 5> bytes{};

    void mark(unsigned stage, Socket& channel) {
        times[stage] = Clock::now();
        bytes[stage] = channel.bytesSent();
    }

    void print() const {
        constexpr std::array names{"hash_and_prepare", "opprf", "shared_equality", "rot_and_shares"};
        std::cout << "{\"absence_breakdown\":{";
        for (unsigned i = 0; i < names.size(); ++i) {
            auto elapsed = std::chrono::duration<double>(times[i + 1] - times[i]).count();
            std::cout << (i ? ",\"" : "\"") << names[i] << "\":{\"wall_seconds\":" << elapsed
                      << ",\"tx_bytes\":" << bytes[i + 1] - bytes[i] << "}";
        }
        std::cout << "}}";
    }
};

void absence_receiver(Socket& c, u64 keyCount, Blocks& queries, u64 threads, Predicate& output,
                      MatchProfile* profile = nullptr, const block* preparedSeed = nullptr) {
    oc::PRNG rng(oc::sysRandomSeed());
    volePSI::RsCpsiReceiver primitive;
    volePSI::RsCpsiReceiver::Sharing share;
    primitive.init(keyCount, queries.size(), 0, ssp, rng.get<block>(), threads);
    primitive.mPreparedCuckooSeed = preparedSeed;
    if (profile) {
        profile->mark(0, c);
        primitive.mPhaseMarker = [&](unsigned stage) { profile->mark(stage, c); };
    }
    macoro::sync_wait(primitive.receive(queries, share, c));
    if (profile) profile->mark(3, c);
    oc::SoftSpokenShOtReceiver<> rot;
    rot.init(rotFieldBits, true, threads);
    oc::AlignedVector<block> selected(share.mFlagBits.size());
    macoro::sync_wait(rot.receive(share.mFlagBits, selected, rng, c));
    output.receiver.assign(selected.begin(), selected.end());
    output.mapping = std::move(share.mMapping);
    if (profile) profile->mark(4, c);
}

void absence_sender(Socket& c, Blocks& keys, u64 queryCount, u64 threads, Predicate& output,
                    MatchProfile* profile = nullptr) {
    oc::PRNG rng(oc::sysRandomSeed());
    volePSI::RsCpsiSender primitive;
    volePSI::RsCpsiSender::Sharing share;
    primitive.init(keys.size(), queryCount, 0, ssp, rng.get<block>(), threads);
    oc::Matrix<u8> noPayload(keys.size(), 0);
    if (profile) {
        profile->mark(0, c);
        primitive.mPhaseMarker = [&](unsigned stage) { profile->mark(stage, c); };
    }
    macoro::sync_wait(primitive.send(keys, noPayload, share, c));
    if (profile) profile->mark(3, c);
    oc::SoftSpokenShOtSender<> rot;
    rot.init(rotFieldBits, true, threads);
    oc::AlignedVector<std::array<block, 2>> pairs(share.mFlagBits.size());
    macoro::sync_wait(rot.send(pairs, rng, c));
    output.sender.resize(pairs.size());
    for (u64 i = 0; i < pairs.size(); ++i)
        output.sender[i] = pairs[i][share.mFlagBits[i]];
    if (profile) profile->mark(4, c);
}

Predicate absence(Link& link, Blocks& keys, Blocks& queries, u64 threads) {
    Predicate output;
    output.bytes = communicate(link,
        [&](Socket& c) { absence_receiver(c, keys.size(), queries, threads, output); },
        [&](Socket& c) { absence_sender(c, keys, queries.size(), threads, output); });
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

using PartySockets = std::vector<std::optional<Socket>>;

std::vector<u64> sent_to(PartySockets& links) {
    std::vector<u64> counts(links.size());
    for (u64 i = 1; i < links.size(); ++i)
        if (links[i]) counts[i] = links[i]->bytesSent();
    return counts;
}

void print_bytes(const std::vector<u64>& before, const std::vector<u64>& after) {
    std::cout << '[';
    for (u64 i = 1; i < after.size(); ++i)
        std::cout << (i == 1 ? "" : ",") << after[i] - before[i];
    std::cout << ']';
}

Clock::time_point start_phase(std::string_view ready) {
    std::cout << ready << std::endl;
    int64_t epoch;
    if (!(std::cin >> epoch)) throw std::runtime_error("missing benchmark phase start");
    const Clock::time_point start{std::chrono::nanoseconds(epoch)};
    std::this_thread::sleep_until(start);
    return start;
}

template<class T> void send_party(Socket& link, const T& value) {
    macoro::sync_wait(link.send(value));
    macoro::sync_wait(link.flush());
}

template<class T> void receive_party(Socket& link, T& value) {
    macoro::sync_wait(link.recv(value));
}

struct TripleShares {
    Blocks a, b, c;
};

// XOR shares of a vector of field products. The sender supplies a field
// element per row and the receiver supplies its partner element in bits.
void cross_product(Socket& link, const Blocks& local, Blocks& c, bool sender, oc::PRNG& rng) {
    constexpr u64 batch = 2048, degree = 128;
    oc::SoftSpokenShOtSender<> send;
    oc::SoftSpokenShOtReceiver<> recv;
    if (sender) send.init(rotFieldBits, true, 1);
    else recv.init(rotFieldBits, true, 1);
    for (u64 first = 0; first < local.size(); first += batch) {
        const u64 length = std::min<u64>(batch, local.size() - first);
        const u64 count = length * degree;
        Blocks corrections(count);
        if (sender) {
            oc::AlignedVector<std::array<block, 2>> keys(count);
            macoro::sync_wait(send.send(keys, rng, link));
            for (u64 i = 0; i < length; ++i) {
                auto term = local[first + i];
                for (u64 bit = 0; bit < degree; ++bit) {
                    const auto at = i * degree + bit;
                    c[first + i] ^= keys[at][0];
                    corrections[at] = keys[at][0] ^ keys[at][1] ^ term;
                    const auto lo = term.get<u64>(0), hi = term.get<u64>(1);
                    term = block((hi << 1) | (lo >> 63), (lo << 1) ^ ((hi >> 63) * 0x87));
                }
            }
            send_party(link, corrections);
        } else {
            oc::BitVector choices(count);
            for (u64 i = 0; i < length; ++i) {
                for (u64 bit = 0; bit < degree; ++bit)
                    choices[i * degree + bit] = (local[first + i].get<u64>(bit / 64) >> (bit % 64)) & 1;
            }
            oc::AlignedVector<block> keys(count);
            macoro::sync_wait(recv.receive(choices, keys, rng, link));
            receive_party(link, corrections);
            for (u64 i = 0; i < length; ++i) {
                for (u64 bit = 0; bit < degree; ++bit) {
                    const auto at = i * degree + bit;
                    c[first + i] ^= keys[at];
                    if (choices[at]) c[first + i] ^= corrections[at];
                }
            }
        }
    }
}

TripleShares make_triples(PartySockets& links, u64 role, u64 parties, u64 count) {
    TripleShares shares{Blocks(count), Blocks(count), Blocks(count)};
    oc::PRNG rng(oc::sysRandomSeed());
    rng.get(shares.a.data(), count);
    rng.get(shares.b.data(), count);
    for (u64 k = 0; k < count; ++k)
        shares.c[k] = shares.a[k].gf128Mul(shares.b[k]);

    // Each link generates the two cross terms between its endpoints. Their
    // shares are combined after both links finish so no vector is shared
    // by concurrent writers.
    std::vector<std::future<Blocks>> jobs;
    for (u64 peer : {u64(1), u64(2), parties}) {
        if (peer == role) continue;
        jobs.push_back(std::async(std::launch::async, [&, peer] {
            oc::PRNG localRng(oc::sysRandomSeed());
            Blocks product(count, oc::ZeroBlock);
            auto& link = *links[peer];
            if (role < peer) {
                cross_product(link, shares.a, product, true, localRng);
                cross_product(link, shares.b, product, false, localRng);
            } else {
                cross_product(link, shares.b, product, false, localRng);
                cross_product(link, shares.a, product, true, localRng);
            }
            return product;
        }));
    }
    for (auto& job : jobs) {
        auto product = job.get();
        for (u64 k = 0; k < count; ++k) shares.c[k] ^= product[k];
    }
    return shares;
}

// Route input-to-output permutations in a fixed Beneš network. Each
// recursion colors the edges of a degree-two bipartite graph alternately.
void route_permutation(const std::vector<u64>& permutation, u64 offset, u64 level,
                       std::vector<oc::BitVector>& stages) {
    const u64 width = permutation.size(), half = width / 2;
    if (width == 1) return;
    if (width == 2) {
        stages[level][offset / 2] = permutation[0] != 0;
        return;
    }
    std::vector<u64> inverse(width);
    std::vector<int> color(width, -1);
    for (u64 i = 0; i < width; ++i) inverse[permutation[i]] = i;
    std::vector<u64> pending;
    for (u64 i = 0; i < width; ++i) {
        if (color[i] != -1) continue;
        color[i] = 0;
        pending.push_back(i);
        while (!pending.empty()) {
            const auto input = pending.back();
            pending.pop_back();
            for (u64 neighbor : {input ^ half, inverse[permutation[input] ^ half]}) {
                if (color[neighbor] != -1) continue;
                color[neighbor] = 1 - color[input];
                pending.push_back(neighbor);
            }
        }
    }
    std::array<std::vector<u64>, 2> middle{std::vector<u64>(half), std::vector<u64>(half)};
    for (u64 i = 0; i < width; ++i) {
        middle[color[i]][i % half] = permutation[i] % half;
        if (i >= half) continue;
        stages[level][offset / 2 + i] = color[i] != 0;
        stages[stages.size() - level - 1][offset / 2 + i] = color[inverse[i]] != 0;
    }
    route_permutation(middle[0], offset, level + 1, stages);
    route_permutation(middle[1], offset + half, level + 1, stages);
}

Blocks private_gather(Socket& link, u64 slotCount, u64 candidateCount,
                      const std::vector<u64>* positions, const Blocks* masks) {
    const u64 width = std::bit_ceil(slotCount);
    const u64 logWidth = std::bit_width(width) - 1;
    const u64 layerCount = 2 * logWidth - 1, switches = width / 2;
    const bool chooser = positions != nullptr;
    Blocks wires(width, oc::ZeroBlock);
    std::vector<oc::BitVector> stages;
    if (chooser) {
        std::vector<u64> permutation(width, width);
        for (u64 k = 0; k < candidateCount; ++k) {
            if ((*positions)[k] >= slotCount || permutation[(*positions)[k]] != width)
                throw std::runtime_error("invalid private gathering positions");
            permutation[(*positions)[k]] = k;
        }
        u64 tail = candidateCount;
        for (auto& position : permutation)
            if (position == width) position = tail++;
        stages.resize(layerCount, oc::BitVector(switches));
        route_permutation(permutation, 0, 0, stages);
    } else {
        std::copy(masks->begin(), masks->end(), wires.begin());
    }
    oc::PRNG rng(oc::sysRandomSeed());
    oc::SoftSpokenShOtSender<> send;
    oc::SoftSpokenShOtReceiver<> recv;
    if (chooser) recv.init(rotFieldBits, true, 1);
    else send.init(rotFieldBits, true, 1);
    Blocks corrections(3 * switches);
    for (u64 level = 0; level < layerCount; ++level) {
        const u64 stride = width >> (std::min(level, layerCount - level - 1) + 1);
        if (chooser) {
            oc::AlignedVector<block> keys(switches);
            macoro::sync_wait(recv.receive(stages[level], keys, rng, link));
            receive_party(link, corrections);
            for (u64 i = 0; i < switches; ++i) {
                const u64 lo = (i / stride) * 2 * stride + i % stride, hi = lo + stride;
                const bool swap = stages[level][i];
                if (swap) std::swap(wires[lo], wires[hi]);
                const auto delta = keys[i] ^ corrections[3 * i + swap];
                wires[lo] ^= delta;
                wires[hi] ^= delta ^ corrections[3 * i + 2];
            }
        } else {
            oc::AlignedVector<std::array<block, 2>> keys(switches);
            macoro::sync_wait(send.send(keys, rng, link));
            for (u64 i = 0; i < switches; ++i) {
                const u64 lo = (i / stride) * 2 * stride + i % stride, hi = lo + stride;
                const auto freshLo = rng.get<block>(), freshHi = rng.get<block>();
                corrections[3 * i] = keys[i][0] ^ wires[lo] ^ freshLo;
                corrections[3 * i + 1] = keys[i][1] ^ wires[hi] ^ freshLo;
                corrections[3 * i + 2] = wires[lo] ^ wires[hi] ^ freshLo ^ freshHi;
                wires[lo] = freshLo;
                wires[hi] = freshHi;
            }
            send_party(link, corrections);
        }
    }
    wires.resize(candidateCount);
    return wires;
}

struct PreparedGather {
    block seed;
    std::vector<u64> positions;
    Blocks mask, share;
};

PreparedGather prepare_gather_receiver(Socket& link, Blocks& queries) {
    PreparedGather prepared;
    oc::PRNG rng(oc::sysRandomSeed());
    prepared.seed = rng.get<block>();
    oc::CuckooIndex<> table;
    table.init(queries.size(), ssp, 0, 3);
    table.insert(queries, prepared.seed);
    prepared.positions.resize(queries.size());
    for (u64 slot = 0; slot < table.mBins.size(); ++slot)
        if (!table.mBins[slot].isEmpty()) prepared.positions[table.mBins[slot].idx()] = slot;
    prepared.share = private_gather(link, table.mBins.size(), queries.size(), &prepared.positions, nullptr);
    return prepared;
}

PreparedGather prepare_gather_sender(Socket& link, u64 count) {
    PreparedGather prepared;
    const auto slots = oc::CuckooIndex<>::selectParams(count, ssp, 0, 3).numBins();
    oc::PRNG rng(oc::sysRandomSeed());
    prepared.mask.resize(slots);
    rng.get(prepared.mask.data(), slots);
    prepared.share = private_gather(link, slots, count, nullptr, &prepared.mask);
    return prepared;
}

Blocks finish_gather_receiver(Socket& link, const Predicate& predicate, PreparedGather& prepared,
                              bool lateMasks) {
    if (predicate.mapping != prepared.positions)
        throw std::runtime_error("the test used a different Cuckoo layout from preprocessing");
    if (lateMasks) {
        Blocks masked(predicate.receiver.size());
        receive_party(link, masked);
        for (u64 k = 0; k < prepared.share.size(); ++k) prepared.share[k] ^= masked[prepared.positions[k]];
    }
    return std::move(prepared.share);
}

void open_blinded(PartySockets& links, u64 role, u64 parties, const TripleShares& shares, Blocks& local) {
    const auto n = local.size();
    Blocks d(n);
    for (u64 k = 0; k < n; ++k) d[k] = local[k] ^ shares.a[k];
    if (role == 1) {
        Blocks peer(n);
        for (u64 i : {u64(2), parties}) {
            receive_party(*links[i], peer);
            for (u64 k = 0; k < n; ++k) d[k] ^= peer[k];
        }
        for (u64 i : {u64(2), parties}) send_party(*links[i], d);
    } else {
        send_party(*links[1], d);
        receive_party(*links[1], d);
    }
    for (u64 k = 0; k < n; ++k) local[k] = shares.c[k] ^ d[k].gf128Mul(shares.b[k]);
    if (role == 1) {
        Blocks peer(n);
        for (u64 i : {u64(2), parties}) {
            receive_party(*links[i], peer);
            for (u64 k = 0; k < n; ++k) local[k] ^= peer[k];
        }
    } else {
        send_party(*links[1], local);
    }
}

int run_party(int argc, char** argv) {
    if (argc != 10 && argc != 11)
        throw std::invalid_argument("usage: align-native party parties exponent query threads role base-port seed-high seed-low [beaver|prepared]");
    const u64 parties = std::stoull(argv[2]), exponent = std::stoull(argv[3]);
    const std::string_view query = argv[4];
    const u64 threads = std::stoull(argv[5]), role = std::stoull(argv[6]), base = std::stoull(argv[7]);
    if (parties < 3 || parties > 10 || exponent < 4 || exponent > 20 || !threads ||
        role < 1 || role > parties || base < 1024 || base > 65503 ||
        (query != "intersection" && query != "difference"))
        throw std::invalid_argument("invalid party configuration");
    const u64 n = u64(1) << exponent;
    const bool difference = query == "difference";
    const std::string_view mode = argc == 11 ? argv[10] : "shared";
    const bool prepared = mode == "prepared";
    const bool secure = mode == "beaver" || prepared;
    if (mode != "shared" && !secure)
        throw std::invalid_argument("invalid reconstruction mode");
    const bool helper = role > 2 && role < parties;
    // Keep each party's Baxos work fixed when screening predicate workers.
    constexpr u64 okvsWorkers = 1;
    auto local = input(role - 1, parties, n);
    PartySockets links(parties + 1);
    const auto connectionStart = Clock::now();
    if (role == 1) {
        for (u64 peer = 2; peer <= parties; ++peer)
            links[peer] = connect_party(1, base + peer, true);
    } else {
        links[1] = connect_party(1, base + role, false);
        if (role == 2) {
            for (u64 peer = 3; peer < parties; ++peer)
                links[peer] = connect_party(2, base + parties + peer, true);
            if (secure) links[parties] = connect_party(2, base + 2 * parties, true);
        } else if (helper || secure) {
            links[2] = connect_party(2, base + parties + role, false);
        }
    }
    const double connectionWall = std::chrono::duration<double>(Clock::now() - connectionStart).count();
    volePSI::Baxos store;
    store.init(n, std::min(n, baxosBinSize), 3, ssp, volePSI::PaxosParam::GF128,
               block(std::stoull(argv[8]), std::stoull(argv[9])));
    oc::PRNG rng(oc::sysRandomSeed());
    Blocks labels, localEncoding;
    block seed;

    const auto beforeOffline = sent_to(links);
    const auto offlineStart = start_phase("ready");
    const auto offlineCpuStart = std::clock();
    if (role == 1) {
        labels.resize(n);
        rng.get(labels.data(), n);
        Blocks mask(store.size()), expanded(store.size());
        store.solve<block>(local, labels, mask, &rng, okvsWorkers);
        std::vector<std::future<void>> sends;
        for (u64 peer = 3; peer < parties; ++peer) {
            auto outgoing = rng.get<block>();
            sends.push_back(std::async(std::launch::async, [&, outgoing, peer] {
                send_party(*links[peer], outgoing);
            }));
            oc::PRNG expander(outgoing);
            expander.get(expanded.data(), expanded.size());
            for (u64 j = 0; j < mask.size(); ++j) mask[j] ^= expanded[j];
        }
        send_party(*links[2], mask);
        for (auto& send : sends) send.get();
    } else if (role == 2) {
        localEncoding.resize(store.size());
        receive_party(*links[1], localEncoding);
    } else if (helper) {
        receive_party(*links[1], seed);
    }
    TripleShares triples;
    Metrics tripleCost;
    if (secure && !helper) {
        tripleCost = timed([&] {
            const auto before = sent_to(links);
            triples = make_triples(links, role, parties, n);
            const auto after = sent_to(links);
            u64 bytes = 0;
            for (u64 i = 1; i < after.size(); ++i) bytes += after[i] - before[i];
            return bytes;
        });
    }
    PreparedGather labelSetup, lastSetup;
    if (prepared) {
        if (role == 1) {
            auto prepareLast = std::async(std::launch::async, [&] {
                return prepare_gather_receiver(*links[parties], local);
            });
            labelSetup = prepare_gather_receiver(*links[2], labels);
            lastSetup = prepareLast.get();
        } else if (role == 2) {
            labelSetup = prepare_gather_sender(*links[1], n);
        } else if (role == parties) {
            lastSetup = prepare_gather_sender(*links[1], n);
        }
    }
    const double offlineWall = std::chrono::duration<double>(Clock::now() - offlineStart).count();
    const double offlineCpu = double(std::clock() - offlineCpuStart) / CLOCKS_PER_SEC;
    const auto beforeOnline = sent_to(links);
    const auto onlineStart = start_phase("offline-ready");
    const auto onlineCpuStart = std::clock();
    u64 matches = 0;
    std::vector<u8> decisions;
    const auto elapsedOnline = [&] {
        return std::chrono::duration<double>(Clock::now() - onlineStart).count();
    };
    double labelComplete = 0, lastComplete = 0, aggregateComplete = 0;
    MatchProfile lastProfile;
    if (role == 1) {
        Predicate label, last;
        Blocks labelRemote, lastRemote;
        auto lastTest = std::async(std::launch::async, [&] {
            auto& channel = *links[parties];
            const auto preparedSeed = prepared ? &lastSetup.seed : nullptr;
            if (difference) absence_receiver(channel, n, local, threads, last, &lastProfile, preparedSeed);
            else membership_receiver(channel, n, local, threads, last, preparedSeed);
            if (prepared) {
                lastRemote = finish_gather_receiver(channel, last, lastSetup, difference);
            } else if (secure) {
                lastRemote = private_gather(channel, last.receiver.size(), n, &last.mapping, nullptr);
            } else {
                lastRemote.resize(last.receiver.size());
                receive_party(channel, lastRemote);
            }
            lastComplete = elapsedOnline();
        });
        membership_receiver(*links[2], n, labels, threads, label, prepared ? &labelSetup.seed : nullptr);
        if (prepared) {
            labelRemote = finish_gather_receiver(*links[2], label, labelSetup, false);
        } else if (secure) {
            labelRemote = private_gather(*links[2], label.receiver.size(), n, &label.mapping, nullptr);
        } else {
            labelRemote.resize(label.receiver.size());
            receive_party(*links[2], labelRemote);
        }
        labelComplete = elapsedOnline();
        lastTest.get();
        decisions.resize(n);
        Blocks combined;
        if (secure) combined.resize(n);
        for (u64 i = 0; i < n; ++i) {
            const auto j = label.mapping[i], k = last.mapping[i];
            const block labelValue = label.receiver[j] ^ labelRemote[secure ? i : j];
            const block lastValue = last.receiver[k] ^ lastRemote[secure ? i : k];
            if (secure) {
                combined[i] = labelValue ^ lastValue;
            } else {
                decisions[i] = (labelValue ^ lastValue) == oc::ZeroBlock;
            }
            matches += decisions[i];
        }
        if (secure) {
            open_blinded(links, role, parties, triples, combined);
            for (u64 i = 0; i < n; ++i) {
                decisions[i] = combined[i] == oc::ZeroBlock;
                matches += decisions[i];
            }
        }
    } else if (role == 2) {
        const auto encodingSize = store.size();
        std::vector<std::future<Blocks>> incoming;
        for (u64 peer = 3; peer < parties; ++peer) {
            incoming.push_back(std::async(std::launch::async, [&, peer, encodingSize] {
                Blocks received(encodingSize);
                receive_party(*links[peer], received);
                return received;
            }));
        }
        Blocks decoded(n), aggregate(encodingSize);
        store.decode<block>(local, decoded, localEncoding, okvsWorkers);
        store.solve<block>(local, decoded, aggregate, &rng, okvsWorkers);
        Blocks().swap(localEncoding);
        for (auto& transfer : incoming) {
            const auto received = transfer.get();
            for (u64 j = 0; j < aggregate.size(); ++j) aggregate[j] ^= received[j];
        }
        store.decode<block>(local, decoded, aggregate, okvsWorkers);
        aggregateComplete = elapsedOnline();
        Predicate label;
        membership_sender(*links[1], decoded, n, threads, label, prepared ? &labelSetup.mask : nullptr);
        if (prepared) {
            open_blinded(links, role, parties, triples, labelSetup.share);
        } else if (secure) {
            auto share = private_gather(*links[1], label.sender.size(), n, nullptr, &label.sender);
            open_blinded(links, role, parties, triples, share);
        } else {
            send_party(*links[1], label.sender);
        }
    } else if (helper) {
        Blocks encoding(store.size()), refreshed(store.size()), decoded(n);
        oc::PRNG expander(seed);
        expander.get(encoding.data(), encoding.size());
        store.decode<block>(local, decoded, encoding, okvsWorkers);
        store.solve<block>(local, decoded, refreshed, &rng, okvsWorkers);
        send_party(*links[2], refreshed);
    } else {
        Predicate last;
        if (difference) absence_sender(*links[1], local, n, threads, last, &lastProfile);
        else membership_sender(*links[1], local, n, threads, last, prepared ? &lastSetup.mask : nullptr);
        if (prepared) {
            if (difference) {
                for (u64 slot = 0; slot < last.sender.size(); ++slot) last.sender[slot] ^= lastSetup.mask[slot];
                send_party(*links[1], last.sender);
            }
            open_blinded(links, role, parties, triples, lastSetup.share);
        } else if (secure) {
            auto share = private_gather(*links[1], last.sender.size(), n, nullptr, &last.sender);
            open_blinded(links, role, parties, triples, share);
        } else {
            send_party(*links[1], last.sender);
        }
    }
    const double onlineWall = elapsedOnline();
    const double onlineCpu = double(std::clock() - onlineCpuStart) / CLOCKS_PER_SEC;
    const auto afterOnline = sent_to(links);
    if (role == 1) {
        for (u64 i = 0; i < n; ++i) {
            const bool expected = difference ? (i >= n / 8 && i < n / 4) : i < n / 8;
            if (decisions[i] != expected) throw std::runtime_error("distributed result differs from oracle");
        }
    }
    std::cout << std::setprecision(14) << "{\"party\":" << role
              << ",\"reconstruction\":\"" << mode << "\""
              << ",\"connection_wall_seconds\":"
              << connectionWall << ",\"offline\":{\"wall_seconds\":" << offlineWall
              << ",\"cpu_seconds\":" << offlineCpu << ",\"sent_to\":";
    print_bytes(beforeOffline, beforeOnline);
    std::cout << "},\"online\":{\"wall_seconds\":" << onlineWall
              << ",\"cpu_seconds\":" << onlineCpu << ",\"sent_to\":";
    print_bytes(beforeOnline, afterOnline);
    std::cout << "}";
    if (role == 1)
        std::cout << ",\"verified\":true,\"matches\":" << matches
                  << ",\"label_completion_seconds\":" << labelComplete
                  << ",\"last_test_completion_seconds\":" << lastComplete;
    if (role == 2)
        std::cout << ",\"aggregation_completion_seconds\":" << aggregateComplete;
    if (difference && (role == 1 || role == parties)) {
        std::cout << ",\"profile\":";
        lastProfile.print();
    }
    if (secure && !helper) {
        std::cout << ",\"triple_preprocessing\":";
        tripleCost.print();
    }
    std::cout << "}\n";
    return 0;
}
} // namespace

int main(int argc, char** argv) {
    try {
        if (argc > 1 && std::string_view(argv[1]) == "party") return run_party(argc, argv);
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
