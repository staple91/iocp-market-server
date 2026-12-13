#pragma once
#include "Protocol.h"
#include <array>
#include <cstddef>

class Server;
class Session;

// 패킷 ID → 처리 함수 테이블.
// IOCP 워커에서 호출됨. 검증만 하고 실제 일은 DB 작업으로 넘김
class PacketHandler
{
public:
    explicit PacketHandler(Server& server);

    // false 면 프로토콜 위반 → 끊음
    bool Dispatch(Session& session, const char* data, size_t size);

private:
    using HandlerFunc = bool (PacketHandler::*)(Session&, const char*, size_t);

    bool HandleLogin(Session& s, const char* data, size_t size);
    bool HandleInventory(Session& s, const char* data, size_t size);
    bool HandleMarketRegister(Session& s, const char* data, size_t size);
    bool HandleMarketList(Session& s, const char* data, size_t size);
    bool HandleMarketBuy(Session& s, const char* data, size_t size);
    bool HandleMarketCancel(Session& s, const char* data, size_t size);

    Server& server_;
    std::array<HandlerFunc, static_cast<size_t>(proto::PacketId::MAX)> table_{};
};
