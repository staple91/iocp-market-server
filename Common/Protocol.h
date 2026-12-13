#pragma once
// 서버/더미 공용 패킷 정의
// [size(2)][id(2)][body] / little endian, pack(1)

#include <cstdint>

namespace proto
{
    constexpr uint16_t kMaxPacketSize   = 8 * 1024;
    constexpr int      kMaxInventory    = 200;     // 인벤 조회 최대 개수
    constexpr int      kMarketPageSize  = 20;      // 목록 한 페이지
    constexpr int64_t  kMaxPrice        = 1'000'000'000'000LL;

    enum class PacketId : uint16_t
    {
        NONE = 0,
        C_LOGIN,            S_LOGIN,
        C_INVENTORY,        S_INVENTORY,
        C_MARKET_REGISTER,  S_MARKET_REGISTER,
        C_MARKET_LIST,      S_MARKET_LIST,
        C_MARKET_BUY,       S_MARKET_BUY,
        C_MARKET_CANCEL,    S_MARKET_CANCEL,
        MAX
    };

    // 4~10 은 프로시저가 그대로 돌려주는 값이라 sql/procedures.sql 이랑 맞춰야 함
    // 음수는 서버 쪽 오류
    enum class Result : int16_t
    {
        DB_ERROR          = -1,
        OK                = 0,
        NOT_LOGGED_IN     = 1,
        ALREADY_LOGGED_IN = 2,
        INVALID_REQUEST   = 3,
        ACCOUNT_NOT_FOUND = 4,
        ITEM_NOT_FOUND    = 5,  // 내 인벤에 없음
        LISTING_NOT_FOUND = 6,  // 이미 팔렸거나 취소됨
        NOT_OWNER         = 7,  // 내 등록 건 아님
        CANNOT_BUY_OWN    = 8,  // 자기 물건 구매
        NOT_ENOUGH_GOLD   = 9,
        GOLD_OVERFLOW     = 10,
        SERVER_BUSY       = 11,
    };

    inline const char* ToString(Result r)
    {
        switch (r)
        {
        case Result::OK:                return "OK";
        case Result::NOT_LOGGED_IN:     return "NOT_LOGGED_IN";
        case Result::ALREADY_LOGGED_IN: return "ALREADY_LOGGED_IN";
        case Result::INVALID_REQUEST:   return "INVALID_REQUEST";
        case Result::ACCOUNT_NOT_FOUND: return "ACCOUNT_NOT_FOUND";
        case Result::ITEM_NOT_FOUND:    return "ITEM_NOT_FOUND";
        case Result::LISTING_NOT_FOUND: return "LISTING_NOT_FOUND";
        case Result::NOT_OWNER:         return "NOT_OWNER";
        case Result::CANNOT_BUY_OWN:    return "CANNOT_BUY_OWN";
        case Result::NOT_ENOUGH_GOLD:   return "NOT_ENOUGH_GOLD";
        case Result::GOLD_OVERFLOW:     return "GOLD_OVERFLOW";
        case Result::SERVER_BUSY:       return "SERVER_BUSY";
        case Result::DB_ERROR:          return "DB_ERROR";
        }
        return "UNKNOWN";
    }

#pragma pack(push, 1)

    struct PacketHeader
    {
        uint16_t size;
        PacketId id;
    };

    // 헤더는 생성자에서 채움. memset 으로 통째로 밀면 헤더 날아감
    template <typename T, PacketId Id>
    struct PacketBase
    {
        PacketHeader header;
        PacketBase() { header.size = static_cast<uint16_t>(sizeof(T)); header.id = Id; }
    };

    struct ItemInfo
    {
        int64_t itemUid = 0;
        int32_t itemId  = 0;
        int32_t count   = 0;
    };

    struct MarketEntry
    {
        int64_t marketId = 0;
        int64_t sellerId = 0;
        int32_t itemId   = 0;
        int32_t count    = 0;
        int64_t price    = 0;
    };

    // ---- 로그인 ----
    struct C_Login : PacketBase<C_Login, PacketId::C_LOGIN>
    {
        int64_t accountId = 0;
    };
    struct S_Login : PacketBase<S_Login, PacketId::S_LOGIN>
    {
        Result result = Result::OK;
    };

    // ---- 인벤토리 ----
    struct C_Inventory : PacketBase<C_Inventory, PacketId::C_INVENTORY>
    {
    };
    // 뒤에 ItemInfo[count] 붙음 (header.size = 전체 길이)
    struct S_Inventory : PacketBase<S_Inventory, PacketId::S_INVENTORY>
    {
        Result   result = Result::OK;
        int64_t  gold   = 0;
        uint16_t count  = 0;
    };

    // ---- 거래소 등록 ----
    struct C_MarketRegister : PacketBase<C_MarketRegister, PacketId::C_MARKET_REGISTER>
    {
        int64_t itemUid = 0;
        int64_t price   = 0;
    };
    struct S_MarketRegister : PacketBase<S_MarketRegister, PacketId::S_MARKET_REGISTER>
    {
        Result  result   = Result::OK;
        int64_t marketId = 0;
    };

    // ---- 거래소 목록 (키셋 페이징) ----
    // 첫 페이지: lastPrice = -1, lastMarketId = 0
    // 다음 페이지: 직전 응답 마지막 항목의 (price, marketId)
    struct C_MarketList : PacketBase<C_MarketList, PacketId::C_MARKET_LIST>
    {
        int32_t itemId       = 0;   // 0 이면 전체
        int64_t lastPrice    = -1;
        int64_t lastMarketId = 0;
    };
    // 뒤에 MarketEntry[count]
    struct S_MarketList : PacketBase<S_MarketList, PacketId::S_MARKET_LIST>
    {
        Result   result = Result::OK;
        uint16_t count  = 0;
    };

    // ---- 거래소 구매 ----
    struct C_MarketBuy : PacketBase<C_MarketBuy, PacketId::C_MARKET_BUY>
    {
        int64_t marketId = 0;
    };
    struct S_MarketBuy : PacketBase<S_MarketBuy, PacketId::S_MARKET_BUY>
    {
        Result  result     = Result::OK;
        int64_t marketId   = 0;
        int64_t itemUid    = 0;
        int64_t remainGold = 0;
    };

    // ---- 거래소 등록 취소 ----
    struct C_MarketCancel : PacketBase<C_MarketCancel, PacketId::C_MARKET_CANCEL>
    {
        int64_t marketId = 0;
    };
    struct S_MarketCancel : PacketBase<S_MarketCancel, PacketId::S_MARKET_CANCEL>
    {
        Result  result   = Result::OK;
        int64_t marketId = 0;
        int64_t itemUid  = 0;
    };

#pragma pack(pop)

} // namespace proto
