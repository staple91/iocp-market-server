#include "Server.h"
#include "Logger.h"
#include "Session.h"
#include <string>

namespace
{
    // 워커 종료용 key
    constexpr ULONG_PTR kExitKey = 1;
}

Server::Server()
    : handler_(*this)
{
}

Server::~Server()
{
    Stop();
}

bool Server::Start(const ServerConfig& config)
{
    config_ = config;

    WSADATA wsa;
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0)
    {
        Log("[server] WSAStartup failed");
        return false;
    }

    if (!db_.Start(config_))
    {
        Log("[server] DB connection failed");
        return false;
    }

    iocp_ = CreateIoCompletionPort(INVALID_HANDLE_VALUE, nullptr, 0, 0);
    if (iocp_ == nullptr)
    {
        Log("[server] CreateIoCompletionPort failed: %lu", GetLastError());
        return false;
    }

    listen_ = WSASocketW(AF_INET, SOCK_STREAM, IPPROTO_TCP, nullptr, 0, WSA_FLAG_OVERLAPPED);
    if (listen_ == INVALID_SOCKET)
    {
        Log("[server] socket failed: %d", WSAGetLastError());
        return false;
    }

    sockaddr_in addr{};
    addr.sin_family      = AF_INET;
    addr.sin_port        = htons(config_.port);
    addr.sin_addr.s_addr = htonl(INADDR_ANY);

    if (bind(listen_, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == SOCKET_ERROR ||
        listen(listen_, SOMAXCONN) == SOCKET_ERROR)
    {
        Log("[server] bind/listen failed on port %u: %d", config_.port, WSAGetLastError());
        return false;
    }

    running_ = true;
    for (int i = 0; i < config_.workerThreads; ++i)
        workers_.emplace_back(&Server::WorkerLoop, this);
    acceptThread_ = std::thread(&Server::AcceptLoop, this);

    Log("[server] listening on port %u (io workers %d, db workers %d)",
        config_.port, config_.workerThreads, config_.dbThreads);
    return true;
}

void Server::Stop()
{
    if (!running_.exchange(false))
        return;

    Log("[server] stopping...");

    // 1) 새 접속 차단
    closesocket(listen_);
    listen_ = INVALID_SOCKET;
    if (acceptThread_.joinable())
        acceptThread_.join();

    // 2) 세션 다 끊기
    std::vector<std::shared_ptr<Session>> all;
    {
        std::lock_guard<std::mutex> lock(sessionLock_);
        for (auto& kv : sessions_)
            all.push_back(kv.second);
    }
    for (auto& s : all)
        s->Disconnect("server shutdown");
    all.clear();

    // 3) 받은 DB 작업은 끝까지 처리 (구매 중간에 버리지 않게)
    db_.Stop();

    // 4) IOCP 워커 종료
    for (size_t i = 0; i < workers_.size(); ++i)
        PostQueuedCompletionStatus(iocp_, 0, kExitKey, nullptr);
    for (auto& t : workers_)
        if (t.joinable())
            t.join();
    workers_.clear();

    CloseHandle(iocp_);
    iocp_ = nullptr;
    WSACleanup();
    Log("[server] stopped");
}

void Server::AcceptLoop()
{
    while (running_)
    {
        sockaddr_in addr{};
        int addrLen = sizeof(addr);
        // TODO: AcceptEx 로 바꾸기
        SOCKET client = accept(listen_, reinterpret_cast<sockaddr*>(&addr), &addrLen);
        if (client == INVALID_SOCKET)
        {
            if (!running_)
                break;
            continue;
        }

        BOOL noDelay = TRUE;   // 작은 패킷 위주라 Nagle 끔
        setsockopt(client, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&noDelay), sizeof(noDelay));

        char ip[INET_ADDRSTRLEN] = {};
        inet_ntop(AF_INET, &addr.sin_addr, ip, sizeof(ip));
        std::string address = std::string(ip) + ":" + std::to_string(ntohs(addr.sin_port));

        if (CreateIoCompletionPort(reinterpret_cast<HANDLE>(client), iocp_, 0, 0) == nullptr)
        {
            closesocket(client);
            continue;
        }

        auto session = std::make_shared<Session>(*this, client, nextSessionId_++, std::move(address));
        {
            std::lock_guard<std::mutex> lock(sessionLock_);
            sessions_.emplace(session->Id(), session);
        }
        session->Start();
    }
}

void Server::WorkerLoop()
{
    for (;;)
    {
        DWORD       bytes = 0;
        ULONG_PTR   key = 0;
        OVERLAPPED* overlapped = nullptr;

        const BOOL ok = GetQueuedCompletionStatus(iocp_, &bytes, &key, &overlapped, INFINITE);

        if (overlapped == nullptr)
        {
            if (key == kExitKey || !ok)
                return;
            continue;
        }

        IoContext* ctx = CONTAINING_RECORD(overlapped, IoContext, overlapped);
        // owner 를 꺼내 와서 처리 끝날 때까지 세션 유지. 다음 I/O 는 다시 잡음
        std::shared_ptr<Session> session = std::move(ctx->owner);
        if (session)
            session->OnIoComplete(ctx, ok != FALSE, bytes);
    }
}

bool Server::TryLogin(const std::shared_ptr<Session>& session, int64_t accountId)
{
    std::lock_guard<std::mutex> lock(sessionLock_);

    // 로그인 확인하는 사이 끊겼으면 등록하면 안 됨. OnSessionClosed 랑 같은 락이라 순서 보장
    if (!session->IsConnected() || session->AccountId() != 0)
        return false;
    if (logins_.count(accountId) != 0)
        return false;

    logins_.emplace(accountId, session);
    session->SetAccountId(accountId);
    return true;
}

void Server::OnSessionClosed(const std::shared_ptr<Session>& session)
{
    std::lock_guard<std::mutex> lock(sessionLock_);

    sessions_.erase(session->Id());

    const int64_t accountId = session->AccountId();
    if (accountId != 0)
    {
        auto it = logins_.find(accountId);
        if (it != logins_.end() && it->second == session)
            logins_.erase(it);
    }
}

void Server::PrintStats()
{
    size_t sessionCount = 0, loginCount = 0;
    {
        std::lock_guard<std::mutex> lock(sessionLock_);
        sessionCount = sessions_.size();
        loginCount   = logins_.size();
    }
    const DbStats s = db_.TakeStats();
    Log("[stat] sessions=%zu logins=%zu | db processed=%llu avg=%.2fms max=%.2fms queue=%zu",
        sessionCount, loginCount, s.processed,
        s.avgLatencyUs / 1000.0, s.maxLatencyUs / 1000.0, s.queueSize);
}
