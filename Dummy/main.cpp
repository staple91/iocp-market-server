// 테스트용 더미
//   MarketDummy func
//   MarketDummy race <buyers> [listings]
//   MarketDummy load <clients> <seconds>
// 옵션: --host / --port
// 돌리기 전에 sql/seed.sql 로 초기화할 것

#include "Client.h"
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <mutex>
#include <random>
#include <string>
#include <thread>
#include <vector>

using namespace proto;
using Clock = std::chrono::steady_clock;

namespace
{
    std::string g_host = "127.0.0.1";
    uint16_t    g_port = 7777;

    // seed.sql 기준 계정 a 아이템 uid = 100000 + (a-1)*10 + 0~9
    int64_t FirstItemUid(int64_t accountId) { return 100000 + (accountId - 1) * 10; }

    int g_fail = 0;
    void Check(bool cond, const char* what)
    {
        std::printf("  [%s] %s\n", cond ? "PASS" : "FAIL", what);
        if (!cond)
            ++g_fail;
    }

    bool ConnectLogin(Client& c, int64_t accountId)
    {
        return c.Connect(g_host, g_port) && c.Login(accountId) == Result::OK;
    }

    // ---- func ----
    int RunFunc()
    {
        std::printf("== functional test ==\n");
        Client c1, c2, c3;

        // 로그인 전 요청
        int64_t gold = 0;
        std::vector<ItemInfo> items;
        Check(c1.Connect(g_host, g_port), "connect");
        Check(c1.Inventory(gold, items) == Result::NOT_LOGGED_IN, "request before login -> NOT_LOGGED_IN");

        // 로그인
        Check(c1.Login(999999) == Result::ACCOUNT_NOT_FOUND, "unknown account -> ACCOUNT_NOT_FOUND");
        Check(c1.Login(1) == Result::OK, "login account 1");
        Check(c1.Login(1) == Result::ALREADY_LOGGED_IN, "login twice on same session -> ALREADY_LOGGED_IN");
        Check(c3.Connect(g_host, g_port) && c3.Login(1) == Result::ALREADY_LOGGED_IN,
              "same account from another session -> ALREADY_LOGGED_IN");
        c3.Close();

        int64_t gold1 = 0;
        Check(c1.Inventory(gold1, items) == Result::OK && items.size() == 10, "inventory: 10 items");

        // 등록
        const int64_t item0 = FirstItemUid(1);
        int64_t m1 = 0, tmp = 0;
        Check(c1.Register(item0, 0, tmp) == Result::INVALID_REQUEST, "price 0 -> INVALID_REQUEST");
        Check(c1.Register(item0, 500, m1) == Result::OK && m1 > 0, "register item0 at 500");
        Check(c1.Register(item0, 500, tmp) == Result::ITEM_NOT_FOUND, "register same item again -> ITEM_NOT_FOUND");
        Check(c1.Register(FirstItemUid(2), 500, tmp) == Result::ITEM_NOT_FOUND, "register other's item -> ITEM_NOT_FOUND");
        Check(c1.Inventory(gold, items) == Result::OK && items.size() == 9, "inventory: 9 items after register");

        // 목록
        Check(ConnectLogin(c2, 2), "login account 2");
        const int32_t itemId0 = static_cast<int32_t>((0 * 7) % 50 + 1);
        std::vector<MarketEntry> entries;
        bool found = false;
        if (c2.List(itemId0, -1, 0, entries) == Result::OK)
            for (auto& e : entries)
                found |= (e.marketId == m1 && e.price == 500 && e.sellerId == 1);
        Check(found, "list shows the listing");

        // 구매
        int64_t gold2 = 0;
        c2.Inventory(gold2, items);
        int64_t uid = 0, remain = 0;
        Check(c1.Buy(m1, uid, remain) == Result::CANNOT_BUY_OWN, "buy own listing -> CANNOT_BUY_OWN");
        Check(c2.Buy(m1, uid, remain) == Result::OK && uid == item0 && remain == gold2 - 500, "account 2 buys it");
        Check(c2.Buy(m1, uid, remain) == Result::LISTING_NOT_FOUND, "buy again -> LISTING_NOT_FOUND");

        int64_t gold1After = 0;
        c1.Inventory(gold1After, items);
        Check(gold1After == gold1 + 500, "seller received 500 gold");
        bool has = false;
        c2.Inventory(gold, items);
        for (auto& it : items)
            has |= (it.itemUid == item0);
        Check(has, "buyer owns item0");

        // 취소
        int64_t m2 = 0;
        Check(c2.Register(item0, 1000, m2) == Result::OK, "account 2 re-registers item0");
        Check(c1.Cancel(m2, uid) == Result::NOT_OWNER, "cancel other's listing -> NOT_OWNER");
        Check(c2.Cancel(m2, uid) == Result::OK && uid == item0, "cancel own listing");
        Check(c2.Cancel(m2, uid) == Result::LISTING_NOT_FOUND, "cancel again -> LISTING_NOT_FOUND");

        // 골드 부족
        int64_t m3 = 0;
        Check(c2.Register(item0, 900000000, m3) == Result::OK, "register at 900,000,000");
        Check(c1.Buy(m3, uid, remain) == Result::NOT_ENOUGH_GOLD, "buy without enough gold -> NOT_ENOUGH_GOLD");
        c2.Cancel(m3, uid);

        // 페이징: 남은 9개 올리고 끝까지 넘겨서 순서/개수 확인
        c1.Inventory(gold, items);
        int64_t mid = 0;
        for (size_t i = 0; i < items.size(); ++i)
            c1.Register(items[i].itemUid, 100 + static_cast<int64_t>(i % 3) * 10, mid);

        int64_t lastPrice = -1, lastId = 0, prevPrice = -1, prevId = 0;
        size_t total = 0;
        bool ordered = true;
        for (;;)
        {
            if (c1.List(0, lastPrice, lastId, entries) != Result::OK || entries.empty())
                break;
            for (auto& e : entries)
            {
                ordered &= (e.price > prevPrice || (e.price == prevPrice && e.marketId > prevId));
                prevPrice = e.price;
                prevId    = e.marketId;
            }
            total += entries.size();
            lastPrice = entries.back().price;
            lastId    = entries.back().marketId;
        }
        Check(ordered && total == items.size(), "keyset paging returns all listings in (price, id) order");

        // 모르는 패킷 보내면 끊겨야 함
        PacketHeader bad;
        bad.size = sizeof(PacketHeader);
        bad.id   = static_cast<PacketId>(999);
        Check(c3.Connect(g_host, g_port) && c3.SendRaw(&bad, sizeof(bad)) && c3.WaitClosed(3000),
              "unknown packet id -> disconnected");

        std::printf("== %s (%d failed) ==\n", g_fail == 0 ? "ALL PASS" : "FAILED", g_fail);
        return g_fail == 0 ? 0 : 1;
    }

    // ---- race ----
    // 판매자 1명이 L개 올리고 N명이 동시에 전부 사려고 함.
    // 건마다 정확히 1명만 성공해야 정상
    int RunRace(int buyers, int listings)
    {
        std::printf("== race test: %d buyers x %d listings ==\n", buyers, listings);
        listings = std::min(listings, 10);

        Client seller;
        if (!ConnectLogin(seller, 1))
        {
            std::printf("seller login failed\n");
            return 1;
        }
        std::vector<int64_t> marketIds;
        for (int i = 0; i < listings; ++i)
        {
            int64_t id = 0;
            if (seller.Register(FirstItemUid(1) + i, 100, id) == Result::OK)
                marketIds.push_back(id);
        }

        std::vector<std::atomic<int>> okCount(marketIds.size());
        std::atomic<int> ready{ 0 }, okTotal{ 0 }, notFound{ 0 }, other{ 0 };
        std::atomic<bool> go{ false };

        std::vector<std::thread> threads;
        for (int b = 0; b < buyers; ++b)
        {
            threads.emplace_back([&, b]
            {
                Client c;
                const bool ok = ConnectLogin(c, 2 + b);
                ++ready;
                while (!go.load())
                    std::this_thread::yield();
                if (!ok)
                {
                    ++other;
                    return;
                }

                // 순서를 섞어서 여러 건에 동시에 몰리게
                std::vector<size_t> order(marketIds.size());
                for (size_t i = 0; i < order.size(); ++i) order[i] = i;
                std::shuffle(order.begin(), order.end(), std::mt19937(static_cast<unsigned>(b)));

                for (size_t idx : order)
                {
                    int64_t uid = 0, remain = 0;
                    const Result r = c.Buy(marketIds[idx], uid, remain);
                    if (r == Result::OK)                { ++okCount[idx]; ++okTotal; }
                    else if (r == Result::LISTING_NOT_FOUND) ++notFound;
                    else                                 ++other;
                }
            });
        }

        while (ready.load() < buyers)
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        const auto start = Clock::now();
        go = true;
        for (auto& t : threads)
            t.join();
        const double ms = std::chrono::duration<double, std::milli>(Clock::now() - start).count();

        bool exactlyOnce = true;
        for (auto& c : okCount)
            exactlyOnce &= (c.load() == 1);

        std::printf("  buy requests: %d (OK %d, LISTING_NOT_FOUND %d, other %d) in %.1f ms\n",
                    buyers * static_cast<int>(marketIds.size()), okTotal.load(), notFound.load(), other.load(), ms);
        Check(okTotal.load() == static_cast<int>(marketIds.size()), "total successful buys == listings");
        Check(exactlyOnce, "every listing sold exactly once");
        Check(other.load() == 0, "no unexpected errors");
        std::printf("  -> run sql/verify.sql to check gold/item totals\n");
        return g_fail == 0 ? 0 : 1;
    }

    // ---- load ----
    struct ThreadStats
    {
        std::vector<uint32_t>          latencyUs;
        std::map<std::string, int64_t> counts;   // "Buy:OK" 같은 키
    };

    int RunLoad(int clients, int seconds)
    {
        std::printf("== load test: %d clients, %d seconds ==\n", clients, seconds);

        std::vector<ThreadStats> stats(clients);
        std::atomic<int> ready{ 0 }, loginFail{ 0 };
        std::atomic<bool> go{ false };
        Clock::time_point deadline;

        std::vector<std::thread> threads;
        for (int i = 0; i < clients; ++i)
        {
            threads.emplace_back([&, i]
            {
                ThreadStats& st = stats[i];
                const int64_t me = 1 + i;
                std::mt19937 rng(static_cast<unsigned>(me * 7919));
                Client c;
                int64_t gold = 0;
                std::vector<ItemInfo> inv;
                std::vector<int64_t>  myListings;
                std::vector<MarketEntry> lastList;

                const bool ok = ConnectLogin(c, me) && c.Inventory(gold, inv) == Result::OK;
                if (!ok) ++loginFail;
                ++ready;
                while (!go.load())
                    std::this_thread::yield();
                if (!ok)
                    return;

                auto record = [&](const char* type, Result r, Clock::time_point t0)
                {
                    st.latencyUs.push_back(static_cast<uint32_t>(
                        std::chrono::duration_cast<std::chrono::microseconds>(Clock::now() - t0).count()));
                    st.counts[std::string(type) + ":" + (r == Client::kNetworkError ? "NETWORK" : ToString(r))]++;
                };

                while (Clock::now() < deadline)
                {
                    const int dice = static_cast<int>(rng() % 100);
                    const auto t0 = Clock::now();

                    if (dice < 40)   // 목록 조회
                    {
                        const int32_t itemId = static_cast<int32_t>(rng() % 51);   // 0 = 전체
                        record("List", c.List(itemId, -1, 0, lastList), t0);
                    }
                    else if (dice < 65)   // 구매
                    {
                        if (lastList.empty()) continue;
                        const MarketEntry e = lastList[rng() % lastList.size()];
                        if (e.sellerId == me) continue;
                        int64_t uid = 0, remain = 0;
                        const Result r = c.Buy(e.marketId, uid, remain);
                        record("Buy", r, t0);
                        if (r == Result::OK)
                        {
                            ItemInfo it;
                            it.itemUid = uid; it.itemId = e.itemId; it.count = e.count;
                            inv.push_back(it);
                        }
                    }
                    else if (dice < 85)   // 등록
                    {
                        if (inv.empty()) continue;
                        const size_t k = rng() % inv.size();
                        int64_t marketId = 0;
                        const Result r = c.Register(inv[k].itemUid, 100 + static_cast<int64_t>(rng() % 1900), marketId);
                        record("Register", r, t0);
                        if (r == Result::OK)
                        {
                            myListings.push_back(marketId);
                            inv.erase(inv.begin() + static_cast<long>(k));
                        }
                    }
                    else if (dice < 95)   // 취소
                    {
                        if (myListings.empty()) continue;
                        const size_t k = rng() % myListings.size();
                        int64_t uid = 0;
                        const Result r = c.Cancel(myListings[k], uid);
                        record("Cancel", r, t0);
                        myListings.erase(myListings.begin() + static_cast<long>(k));   // 성공이든 이미 팔렸든 일단 뺌
                    }
                    else   // 인벤 다시 동기화
                    {
                        record("Inventory", c.Inventory(gold, inv), t0);
                    }
                }
            });
        }

        while (ready.load() < clients)
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        std::printf("  %d clients ready (login failed %d)\n", clients, loginFail.load());

        deadline = Clock::now() + std::chrono::seconds(seconds);
        const auto start = Clock::now();
        go = true;
        for (auto& t : threads)
            t.join();
        const double elapsed = std::chrono::duration<double>(Clock::now() - start).count();

        std::vector<uint32_t> all;
        std::map<std::string, int64_t> counts;
        for (auto& st : stats)
        {
            all.insert(all.end(), st.latencyUs.begin(), st.latencyUs.end());
            for (auto& kv : st.counts)
                counts[kv.first] += kv.second;
        }
        std::sort(all.begin(), all.end());

        auto pct = [&](double p) -> double
        {
            if (all.empty()) return 0;
            const size_t idx = std::min(all.size() - 1, static_cast<size_t>(p * all.size()));
            return all[idx] / 1000.0;
        };
        double sum = 0;
        for (auto v : all) sum += v;

        std::printf("  requests: %zu in %.1fs -> %.0f req/s\n", all.size(), elapsed, all.size() / elapsed);
        std::printf("  latency ms: avg %.2f / p50 %.2f / p99 %.2f / max %.2f\n",
                    all.empty() ? 0 : sum / all.size() / 1000.0, pct(0.50), pct(0.99), pct(1.0));
        for (auto& kv : counts)
            std::printf("    %-32s %lld\n", kv.first.c_str(), kv.second);
        std::printf("  -> run sql/verify.sql to check gold/item totals\n");
        return 0;
    }
}

int main(int argc, char** argv)
{
    WSADATA wsa;
    WSAStartup(MAKEWORD(2, 2), &wsa);

    std::vector<std::string> args;
    for (int i = 1; i < argc; ++i)
    {
        if (std::strcmp(argv[i], "--host") == 0 && i + 1 < argc)      g_host = argv[++i];
        else if (std::strcmp(argv[i], "--port") == 0 && i + 1 < argc) g_port = static_cast<uint16_t>(std::atoi(argv[++i]));
        else args.push_back(argv[i]);
    }

    int rc = 1;
    if (!args.empty() && args[0] == "func")
        rc = RunFunc();
    else if (args.size() >= 2 && args[0] == "race")
        rc = RunRace(std::atoi(args[1].c_str()), args.size() >= 3 ? std::atoi(args[2].c_str()) : 10);
    else if (args.size() >= 3 && args[0] == "load")
        rc = RunLoad(std::atoi(args[1].c_str()), std::atoi(args[2].c_str()));
    else
        std::printf("usage: MarketDummy func | race <buyers> [listings] | load <clients> <seconds> [--host h --port p]\n");

    WSACleanup();
    return rc;
}
