#pragma once
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2tcpip.h>

#include "Protocol.h"
#include <cstdint>
#include <string>
#include <vector>

// 블로킹 클라. 요청 1 → 응답 1
class Client
{
public:
    ~Client() { Close(); }

    bool Connect(const std::string& host, uint16_t port);
    void Close();
    bool IsOpen() const { return socket_ != INVALID_SOCKET; }

    proto::Result Login(int64_t accountId);
    proto::Result Inventory(int64_t& gold, std::vector<proto::ItemInfo>& items);
    proto::Result Register(int64_t itemUid, int64_t price, int64_t& marketId);
    proto::Result List(int32_t itemId, int64_t lastPrice, int64_t lastMarketId,
                       std::vector<proto::MarketEntry>& entries);
    proto::Result Buy(int64_t marketId, int64_t& itemUid, int64_t& remainGold);
    proto::Result Cancel(int64_t marketId, int64_t& itemUid);

    // 프로토콜 위반 테스트용
    bool SendRaw(const void* data, size_t size);
    bool WaitClosed(int timeoutMs);   // 서버가 끊으면 true

    // 통신 실패 (서버 Result 랑 안 겹치는 값. -1 은 DB_ERROR 라 -2)
    static constexpr proto::Result kNetworkError = static_cast<proto::Result>(-2);

private:
    bool RecvPacket(std::vector<char>& packet);

    template <typename Req, typename Resp>
    proto::Result Call(const Req& req, Resp& head, std::vector<char>* raw = nullptr);

    SOCKET            socket_ = INVALID_SOCKET;
    std::vector<char> buf_;
    size_t            bufLen_ = 0;
};
