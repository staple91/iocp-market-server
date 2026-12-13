#include "PacketHandler.h"
#include "DbConnection.h"
#include "MarketDao.h"
#include "Server.h"
#include "Session.h"
#include <cstring>
#include <memory>
#include <vector>

using namespace proto;

namespace
{
    // 고정 길이 요청은 크기가 딱 맞아야 함
    template <typename T>
    bool ReadPacket(const char* data, size_t size, T& out)
    {
        if (size != sizeof(T))
            return false;
        std::memcpy(&out, data, sizeof(T));
        return true;
    }

    // ---- 실패 응답 ----
    // 요청 타입별 실패 응답. 구매/취소는 어느 건인지 알 수 있게 marketId 를 같이 돌려줌
    S_Login          MakeFail(const C_Login&, Result r)          { S_Login res;          res.result = r; return res; }
    S_Inventory      MakeFail(const C_Inventory&, Result r)      { S_Inventory res;      res.result = r; return res; }
    S_MarketRegister MakeFail(const C_MarketRegister&, Result r) { S_MarketRegister res; res.result = r; return res; }
    S_MarketList     MakeFail(const C_MarketList&, Result r)     { S_MarketList res;     res.result = r; return res; }

    S_MarketBuy MakeFail(const C_MarketBuy& req, Result r)
    {
        S_MarketBuy res;
        res.result   = r;
        res.marketId = req.marketId;
        return res;
    }

    S_MarketCancel MakeFail(const C_MarketCancel& req, Result r)
    {
        S_MarketCancel res;
        res.result   = r;
        res.marketId = req.marketId;
        return res;
    }

    // 로그인 여부 + 요청 값 검사. 걸리면 실패 응답 보내고 true
    template <typename Req>
    bool RejectRequest(Session& s, const Req& req, bool valid)
    {
        Result r = Result::OK;
        if (s.AccountId() == 0)
            r = Result::NOT_LOGGED_IN;
        else if (!valid)
            r = Result::INVALID_REQUEST;

        if (r == Result::OK)
            return false;

        s.SendPacket(MakeFail(req, r));
        return true;
    }

    // DB 작업 생성. 큐가 꽉 차서 못 돌리면 req 기준 실패 응답이 나감
    template <typename Req>
    DbJobPtr MakeJob(std::shared_ptr<Session> self, const char* name, const Req& req,
                     std::function<void(DbConnection&)> execute)
    {
        auto job = std::make_shared<DbJob>();
        job->session = self;
        job->name    = name;
        job->execute = std::move(execute);
        job->reject  = [self, req](Result r) { self->SendPacket(MakeFail(req, r)); };
        return job;
    }

    // 헤더 + 원소 N개짜리 가변 응답
    template <typename Head, typename Elem>
    std::vector<char> BuildVariable(Head head, const std::vector<Elem>& elems)
    {
        const size_t total = sizeof(Head) + sizeof(Elem) * elems.size();
        head.header.size = static_cast<uint16_t>(total);

        std::vector<char> buf(total);
        std::memcpy(buf.data(), &head, sizeof(Head));
        if (!elems.empty())
            std::memcpy(buf.data() + sizeof(Head), elems.data(), sizeof(Elem) * elems.size());
        return buf;
    }
}

PacketHandler::PacketHandler(Server& server)
    : server_(server)
{
    table_[static_cast<size_t>(PacketId::C_LOGIN)]           = &PacketHandler::HandleLogin;
    table_[static_cast<size_t>(PacketId::C_INVENTORY)]       = &PacketHandler::HandleInventory;
    table_[static_cast<size_t>(PacketId::C_MARKET_REGISTER)] = &PacketHandler::HandleMarketRegister;
    table_[static_cast<size_t>(PacketId::C_MARKET_LIST)]     = &PacketHandler::HandleMarketList;
    table_[static_cast<size_t>(PacketId::C_MARKET_BUY)]      = &PacketHandler::HandleMarketBuy;
    table_[static_cast<size_t>(PacketId::C_MARKET_CANCEL)]   = &PacketHandler::HandleMarketCancel;
}

bool PacketHandler::Dispatch(Session& session, const char* data, size_t size)
{
    PacketHeader header;
    std::memcpy(&header, data, sizeof(header));

    const size_t index = static_cast<size_t>(header.id);
    if (index >= table_.size() || table_[index] == nullptr)
        return false;   // 모르는 패킷

    return (this->*table_[index])(session, data, size);
}

bool PacketHandler::HandleLogin(Session& s, const char* data, size_t size)
{
    C_Login req;
    if (!ReadPacket(data, size, req))
        return false;

    // 로그인은 반대로 "이미 로그인" 이면 실패라 따로 검사
    if (s.AccountId() != 0 || req.accountId <= 0)
    {
        s.SendPacket(MakeFail(req, (s.AccountId() != 0) ? Result::ALREADY_LOGGED_IN : Result::INVALID_REQUEST));
        return true;
    }

    auto self = s.shared_from_this();
    const int64_t accountId = req.accountId;
    Server* server = &server_;

    s.RunJob(MakeJob(self, "Login", req,
        [self, accountId, server](DbConnection& c)
        {
            S_Login res;
            res.result = MarketDao::Login(c, accountId);
            if (res.result == Result::OK && !server->TryLogin(self, accountId))
                res.result = Result::ALREADY_LOGGED_IN;
            self->SendPacket(res);
        }));
    return true;
}

bool PacketHandler::HandleInventory(Session& s, const char* data, size_t size)
{
    C_Inventory req;
    if (!ReadPacket(data, size, req))
        return false;
    if (RejectRequest(s, req, true))
        return true;

    auto self = s.shared_from_this();
    const int64_t accountId = s.AccountId();

    s.RunJob(MakeJob(self, "Inventory", req,
        [self, accountId](DbConnection& c)
        {
            S_Inventory head;
            std::vector<ItemInfo> items;
            head.result = MarketDao::GetInventory(c, accountId, head.gold, items);
            head.count  = static_cast<uint16_t>(items.size());
            const auto buf = BuildVariable(head, items);
            self->Send(buf.data(), buf.size());
        }));
    return true;
}

bool PacketHandler::HandleMarketRegister(Session& s, const char* data, size_t size)
{
    C_MarketRegister req;
    if (!ReadPacket(data, size, req))
        return false;
    if (RejectRequest(s, req, req.itemUid > 0 && req.price > 0 && req.price <= kMaxPrice))
        return true;

    auto self = s.shared_from_this();
    const int64_t accountId = s.AccountId();
    const int64_t itemUid   = req.itemUid;
    const int64_t price     = req.price;

    s.RunJob(MakeJob(self, "Register", req,
        [self, accountId, itemUid, price](DbConnection& c)
        {
            S_MarketRegister res;
            res.result = MarketDao::Register(c, accountId, itemUid, price, res.marketId);
            self->SendPacket(res);
        }));
    return true;
}

bool PacketHandler::HandleMarketList(Session& s, const char* data, size_t size)
{
    C_MarketList req;
    if (!ReadPacket(data, size, req))
        return false;
    if (RejectRequest(s, req, req.itemId >= 0 && req.lastPrice >= -1 && req.lastMarketId >= 0))
        return true;

    auto self = s.shared_from_this();
    const int32_t itemId       = req.itemId;
    const int64_t lastPrice    = req.lastPrice;
    const int64_t lastMarketId = req.lastMarketId;

    s.RunJob(MakeJob(self, "List", req,
        [self, itemId, lastPrice, lastMarketId](DbConnection& c)
        {
            S_MarketList head;
            std::vector<MarketEntry> entries;
            head.result = MarketDao::List(c, itemId, lastPrice, lastMarketId, entries);
            head.count  = static_cast<uint16_t>(entries.size());
            const auto buf = BuildVariable(head, entries);
            self->Send(buf.data(), buf.size());
        }));
    return true;
}

bool PacketHandler::HandleMarketBuy(Session& s, const char* data, size_t size)
{
    C_MarketBuy req;
    if (!ReadPacket(data, size, req))
        return false;
    if (RejectRequest(s, req, req.marketId > 0))
        return true;

    auto self = s.shared_from_this();
    const int64_t accountId = s.AccountId();
    const int64_t marketId  = req.marketId;

    s.RunJob(MakeJob(self, "Buy", req,
        [self, accountId, marketId](DbConnection& c)
        {
            S_MarketBuy res;
            res.marketId = marketId;
            res.result   = MarketDao::Buy(c, accountId, marketId, res.itemUid, res.remainGold);
            self->SendPacket(res);
        }));
    return true;
}

bool PacketHandler::HandleMarketCancel(Session& s, const char* data, size_t size)
{
    C_MarketCancel req;
    if (!ReadPacket(data, size, req))
        return false;
    if (RejectRequest(s, req, req.marketId > 0))
        return true;

    auto self = s.shared_from_this();
    const int64_t accountId = s.AccountId();
    const int64_t marketId  = req.marketId;

    s.RunJob(MakeJob(self, "Cancel", req,
        [self, accountId, marketId](DbConnection& c)
        {
            S_MarketCancel res;
            res.marketId = marketId;
            res.result   = MarketDao::Cancel(c, accountId, marketId, res.itemUid);
            self->SendPacket(res);
        }));
    return true;
}
