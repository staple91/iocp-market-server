#include "MarketDao.h"
#include "DbConnection.h"
#include "Logger.h"
#include <initializer_list>

using proto::Result;

// 쿼리는 전부 sql/procedures.sql 에 있음. 여기선 CALL 하고 결과만 꺼냄
// 프로시저 결과 첫 컬럼 = 결과 코드 (Protocol.h Result 값 그대로)
// 트랜잭션은 쓰기 프로시저 안에서 열고 닫음. 여기는 재시도만

namespace
{
    constexpr int kMaxAttempts = 3;

    // 데드락(1213)/락 대기 초과(1205)면 CALL 을 처음부터 다시.
    // 프로시저가 롤백하고 에러를 그대로 던져 주니까 다시 부르기만 하면 됨
    template <typename Body>
    Result RunWithRetry(DbConnection& c, const char* name, Body&& body)
    {
        for (int attempt = 1; attempt <= kMaxAttempts; ++attempt)
        {
            c.SetError(0, nullptr);   // 이전 요청 에러가 남아 있으면 재시도 판단이 꼬임

            const Result r = body();
            if (r != Result::DB_ERROR)
                return r;   // OK 거나 골드 부족 같은 정상 실패

            if (!c.IsRetryableError() || attempt == kMaxAttempts)
            {
                Log("[db] %s failed: (%u) %s", name, c.LastErrno(), c.LastError().c_str());
                return Result::DB_ERROR;
            }
            Log("[db] %s retry %d: (%u) %s", name, attempt, c.LastErrno(), c.LastError().c_str());
        }
        return Result::DB_ERROR;
    }

    // CALL 실행. 실패하면 nullptr
    Statement* Call(DbConnection& c, const char* sql, std::initializer_list<int64_t> params)
    {
        Statement* st = c.Stmt(sql);
        if (st == nullptr)
            return nullptr;

        for (int64_t p : params)
            st->Bind(p);

        if (!st->Execute())
            return nullptr;
        return st;
    }

    // 결과 코드 한 행 받기. row[0] 이 결과 코드
    Result FetchResult(Statement* st, std::vector<int64_t>& row)
    {
        if (st == nullptr || !st->Fetch(row) || row.empty())
            return Result::DB_ERROR;

        // 프로시저가 돌려주는 건 0~10. 그 밖의 값이면 DB_ERROR
        if (row[0] < 0 || row[0] > static_cast<int64_t>(Result::GOLD_OVERFLOW))
            return Result::DB_ERROR;
        return static_cast<Result>(row[0]);
    }
}

Result MarketDao::Login(DbConnection& c, int64_t accountId)
{
    std::vector<int64_t> row;
    return FetchResult(Call(c, "CALL sp_login(?)", { accountId }), row);
}

Result MarketDao::GetInventory(DbConnection& c, int64_t accountId,
                               int64_t& gold, std::vector<proto::ItemInfo>& items)
{
    items.clear();

    // 결과 셋 2개: (result, gold) / (item_uid, item_id, count) 목록
    Statement* st = Call(c, "CALL sp_get_inventory(?)", { accountId });
    std::vector<int64_t> row;
    const Result r = FetchResult(st, row);
    if (r != Result::OK)
        return r;
    gold = row[1];

    if (!st->NextResult())
        return Result::DB_ERROR;

    while (st->Fetch(row))
    {
        proto::ItemInfo info;
        info.itemUid = row[0];
        info.itemId  = static_cast<int32_t>(row[1]);
        info.count   = static_cast<int32_t>(row[2]);
        items.push_back(info);
    }
    return Result::OK;
}

// 등록: 인벤에서 빼고 거래소에 넣음
Result MarketDao::Register(DbConnection& c, int64_t sellerId, int64_t itemUid, int64_t price,
                           int64_t& marketId)
{
    return RunWithRetry(c, "Register", [&]() -> Result
    {
        // (result, market_id)
        std::vector<int64_t> row;
        const Result r = FetchResult(Call(c, "CALL sp_market_register(?, ?, ?)", { sellerId, itemUid, price }), row);
        if (r == Result::OK)
            marketId = row[1];
        return r;
    });
}

// 목록: 키셋 페이징. 읽기만 해서 트랜잭션 없음
Result MarketDao::List(DbConnection& c, int32_t itemId, int64_t lastPrice, int64_t lastMarketId,
                       std::vector<proto::MarketEntry>& entries)
{
    entries.clear();

    // (market_id, seller_id, item_id, count, price) 목록. 결과 코드 없음
    Statement* st = Call(c, "CALL sp_market_list(?, ?, ?)", { itemId, lastPrice, lastMarketId });
    if (st == nullptr)
        return Result::DB_ERROR;

    std::vector<int64_t> row;
    while (st->Fetch(row))
    {
        proto::MarketEntry e;
        e.marketId = row[0];
        e.sellerId = row[1];
        e.itemId   = static_cast<int32_t>(row[2]);
        e.count    = static_cast<int32_t>(row[3]);
        e.price    = row[4];
        entries.push_back(e);
    }
    return Result::OK;
}

// 구매: 잠금 순서(등록 건 → 계정 번호순)는 프로시저 안에 있음
Result MarketDao::Buy(DbConnection& c, int64_t buyerId, int64_t marketId,
                      int64_t& itemUid, int64_t& remainGold)
{
    return RunWithRetry(c, "Buy", [&]() -> Result
    {
        // (result, item_uid, remain_gold)
        std::vector<int64_t> row;
        const Result r = FetchResult(Call(c, "CALL sp_market_buy(?, ?)", { buyerId, marketId }), row);
        if (r == Result::OK)
        {
            itemUid    = row[1];
            remainGold = row[2];
        }
        return r;
    });
}

// 취소: 주인 확인 → 로그 → 삭제 → 인벤으로
Result MarketDao::Cancel(DbConnection& c, int64_t sellerId, int64_t marketId, int64_t& itemUid)
{
    return RunWithRetry(c, "Cancel", [&]() -> Result
    {
        // (result, item_uid)
        std::vector<int64_t> row;
        const Result r = FetchResult(Call(c, "CALL sp_market_cancel(?, ?)", { sellerId, marketId }), row);
        if (r == Result::OK)
            itemUid = row[1];
        return r;
    });
}
