#include "Client.h"
#include <cstring>

using namespace proto;

bool Client::Connect(const std::string& host, uint16_t port)
{
    Close();

    socket_ = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (socket_ == INVALID_SOCKET)
        return false;

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port   = htons(port);
    inet_pton(AF_INET, host.c_str(), &addr.sin_addr);

    if (connect(socket_, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == SOCKET_ERROR)
    {
        Close();
        return false;
    }

    BOOL noDelay = TRUE;
    setsockopt(socket_, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&noDelay), sizeof(noDelay));

    DWORD timeoutMs = 10000;   // 10초 안에 응답 없으면 실패
    setsockopt(socket_, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&timeoutMs), sizeof(timeoutMs));

    buf_.assign(kMaxPacketSize * 2, 0);
    bufLen_ = 0;
    return true;
}

void Client::Close()
{
    if (socket_ != INVALID_SOCKET)
    {
        closesocket(socket_);
        socket_ = INVALID_SOCKET;
    }
}

bool Client::SendRaw(const void* data, size_t size)
{
    const char* p = static_cast<const char*>(data);
    size_t sent = 0;
    while (sent < size)
    {
        const int n = send(socket_, p + sent, static_cast<int>(size - sent), 0);
        if (n <= 0)
            return false;
        sent += static_cast<size_t>(n);
    }
    return true;
}

bool Client::RecvPacket(std::vector<char>& packet)
{
    for (;;)
    {
        if (bufLen_ >= sizeof(PacketHeader))
        {
            PacketHeader header;
            std::memcpy(&header, buf_.data(), sizeof(header));
            if (header.size < sizeof(PacketHeader) || header.size > kMaxPacketSize)
                return false;
            if (bufLen_ >= header.size)
            {
                packet.assign(buf_.data(), buf_.data() + header.size);
                std::memmove(buf_.data(), buf_.data() + header.size, bufLen_ - header.size);
                bufLen_ -= header.size;
                return true;
            }
        }

        const int n = recv(socket_, buf_.data() + bufLen_, static_cast<int>(buf_.size() - bufLen_), 0);
        if (n <= 0)
            return false;
        bufLen_ += static_cast<size_t>(n);
    }
}

bool Client::WaitClosed(int timeoutMs)
{
    DWORD t = static_cast<DWORD>(timeoutMs);
    setsockopt(socket_, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&t), sizeof(t));
    char tmp[256];
    const int n = recv(socket_, tmp, sizeof(tmp), 0);
    return n == 0 || (n < 0 && WSAGetLastError() != WSAETIMEDOUT);
}

template <typename Req, typename Resp>
Result Client::Call(const Req& req, Resp& head, std::vector<char>* raw)
{
    if (!SendRaw(&req, sizeof(req)))
        return kNetworkError;

    std::vector<char> packet;
    if (!RecvPacket(packet) || packet.size() < sizeof(Resp))
        return kNetworkError;

    std::memcpy(&head, packet.data(), sizeof(Resp));
    if (head.header.id != Resp().header.id)
        return kNetworkError;

    if (raw != nullptr)
        *raw = std::move(packet);
    return head.result;
}

Result Client::Login(int64_t accountId)
{
    C_Login req;
    req.accountId = accountId;
    S_Login res;
    return Call(req, res);
}

Result Client::Inventory(int64_t& gold, std::vector<ItemInfo>& items)
{
    C_Inventory req;
    S_Inventory res;
    std::vector<char> raw;
    const Result r = Call(req, res, &raw);
    items.clear();
    if (r == kNetworkError)
        return r;

    gold = res.gold;
    if (raw.size() != sizeof(S_Inventory) + sizeof(ItemInfo) * res.count)
        return kNetworkError;
    items.resize(res.count);
    if (res.count > 0)
        std::memcpy(items.data(), raw.data() + sizeof(S_Inventory), sizeof(ItemInfo) * res.count);
    return r;
}

Result Client::Register(int64_t itemUid, int64_t price, int64_t& marketId)
{
    C_MarketRegister req;
    req.itemUid = itemUid;
    req.price   = price;
    S_MarketRegister res;
    const Result r = Call(req, res);
    marketId = res.marketId;
    return r;
}

Result Client::List(int32_t itemId, int64_t lastPrice, int64_t lastMarketId, std::vector<MarketEntry>& entries)
{
    C_MarketList req;
    req.itemId       = itemId;
    req.lastPrice    = lastPrice;
    req.lastMarketId = lastMarketId;
    S_MarketList res;
    std::vector<char> raw;
    const Result r = Call(req, res, &raw);
    entries.clear();
    if (r == kNetworkError)
        return r;

    if (raw.size() != sizeof(S_MarketList) + sizeof(MarketEntry) * res.count)
        return kNetworkError;
    entries.resize(res.count);
    if (res.count > 0)
        std::memcpy(entries.data(), raw.data() + sizeof(S_MarketList), sizeof(MarketEntry) * res.count);
    return r;
}

Result Client::Buy(int64_t marketId, int64_t& itemUid, int64_t& remainGold)
{
    C_MarketBuy req;
    req.marketId = marketId;
    S_MarketBuy res;
    const Result r = Call(req, res);
    itemUid    = res.itemUid;
    remainGold = res.remainGold;
    return r;
}

Result Client::Cancel(int64_t marketId, int64_t& itemUid)
{
    C_MarketCancel req;
    req.marketId = marketId;
    S_MarketCancel res;
    const Result r = Call(req, res);
    itemUid = res.itemUid;
    return r;
}
