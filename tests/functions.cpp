#include "functions.h"
#include "table.h"
#include <algorithm>
#include <chrono>
#include <doctest.h>
#include <random>
#include <unordered_map>

using namespace smt;

namespace {
/// Nanoseconds per call of lookup over keys, repeated to 4M calls; the sum keeps the calls alive.
template <typename F>
double measure(const std::vector<u32> &keys, F lookup) {
    constexpr u32 calls = 1 << 22;
    u64 sum = 0;
    const auto start = std::chrono::steady_clock::now();
    for (u32 i = 0; i < calls; i++)
        sum += lookup(keys[i % keys.size()]);
    const std::chrono::duration<double, std::nano> elapsed = std::chrono::steady_clock::now() - start;
    CHECK(sum != 0);
    return elapsed.count() / calls;
}
}

TEST_CASE("every function maps both ways and nothing else does") {
    const FunctionIndex &index = getFunctionIndex();
    for (u32 i = 0; i < smtTable_functionCount; i++) {
        const GameFunction &f = smtTable_functions[i];
        if (!f.host) {
            CHECK(index.getHost(f.game, f.overlay) == 0);
            continue;
        }
        REQUIRE(index.getHost(f.game, f.overlay) == f.host);
        REQUIRE(index.getGame(f.host) == f.game);
        CHECK(index.getGame(f.host + 1) == 0);
        CHECK(index.getGame(f.host + 4) == 0);
    }
    CHECK(index.getHost(index.exeStart - 4, -1) == 0);
    CHECK(index.getGame(0) == 0);
    CHECK(index.getGame(UINT32_MAX) == 0);
}

TEST_CASE("dense lookups against a sorted search and a hash map") {
    const FunctionIndex &index = getFunctionIndex();
    std::vector<u32> sortedHosts, hosts, games;
    std::unordered_map<u32, u32> byGame;
    for (u32 i = 0; i < smtTable_functionCount; i++) {
        const GameFunction &f = smtTable_functions[i];
        sortedHosts.push_back(f.host);
        hosts.push_back(f.host);
        if (f.overlay < 0) {
            games.push_back(f.game);
            byGame.emplace(f.game, f.host);
        }
    }
    std::ranges::sort(sortedHosts);
    std::mt19937 random(1);
    std::ranges::shuffle(hosts, random);
    std::ranges::shuffle(games, random);
    const double sorted = measure(hosts, [&](u32 h) { return u32{std::ranges::binary_search(sortedHosts, h)}; });
    const double denseHost = measure(hosts, [&](u32 h) { return index.getGame(h); });
    const double hashed = measure(games, [&](u32 g) { return byGame.find(g)->second; });
    const double denseGame = measure(games, [&](u32 g) { return index.getHost(g, -1); });
    MESSAGE("functions " << smtTable_functionCount << ", tables " << index.getSize() << " bytes (exe "
            << index.exe.size() * 4 << ", hosts " << index.hosts.size() * 4 << "); host check: sorted " << sorted
            << " ns, dense " << denseHost << " ns; game to host: hash " << hashed << " ns, dense " << denseGame << " ns");
}
