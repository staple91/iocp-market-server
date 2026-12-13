#pragma once
#include "Platform.h"
#include "Config.h"
#include "DbWorkerPool.h"
#include "PacketHandler.h"
#include <atomic>
#include <memory>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <vector>

class Session;

class Server
{
public:
    Server();
    ~Server();

    bool Start(const ServerConfig& config);
    void Stop();
    void PrintStats();

    const ServerConfig& Config() const { return config_; }
    PacketHandler&      Handler()      { return handler_; }
    DbWorkerPool&       Db()           { return db_; }

    // 중복 로그인 체크. DB 스레드에서 호출
    bool TryLogin(const std::shared_ptr<Session>& session, int64_t accountId);
    void OnSessionClosed(const std::shared_ptr<Session>& session);

private:
    void AcceptLoop();
    void WorkerLoop();

    ServerConfig        config_;
    HANDLE              iocp_   = nullptr;
    SOCKET              listen_ = INVALID_SOCKET;
    std::atomic<bool>   running_{ false };
    std::thread         acceptThread_;
    std::vector<std::thread> workers_;

    DbWorkerPool        db_;
    PacketHandler       handler_;

    std::mutex          sessionLock_;   // sessions_, logins_ 보호
    std::unordered_map<uint64_t, std::shared_ptr<Session>> sessions_;
    std::unordered_map<int64_t, std::shared_ptr<Session>>  logins_;
    std::atomic<uint64_t> nextSessionId_{ 1 };
};
