#pragma once
#include "Protocol.h"
#include <cstdint>
#include <vector>

class DbConnection;

// 거래소/인벤 쿼리. DB 스레드에서만 호출
namespace MarketDao
{
    proto::Result Login(DbConnection& c, int64_t accountId);

    proto::Result GetInventory(DbConnection& c, int64_t accountId,
                               int64_t& gold, std::vector<proto::ItemInfo>& items);

    proto::Result Register(DbConnection& c, int64_t sellerId, int64_t itemUid, int64_t price,
                           int64_t& marketId);

    proto::Result List(DbConnection& c, int32_t itemId, int64_t lastPrice, int64_t lastMarketId,
                       std::vector<proto::MarketEntry>& entries);

    proto::Result Buy(DbConnection& c, int64_t buyerId, int64_t marketId,
                      int64_t& itemUid, int64_t& remainGold);

    proto::Result Cancel(DbConnection& c, int64_t sellerId, int64_t marketId, int64_t& itemUid);
}
