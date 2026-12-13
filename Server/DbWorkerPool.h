#pragma once
#include "Config.h"
#include "Protocol.h"
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

class DbConnection;
class Session;

// DB 스레드에서 돌릴 작업.
// session 을 shared_ptr 로 잡고 있어서 도중에 끊겨도 작업 끝날 때까진 안 죽음
struct DbJob
{
    std::shared_ptr<Session>                session;
    const char*                             name = "";
    std::function<void(DbConnection&)>      execute;   // DB 처리 + 응답 전송
    std::function<void(proto::Result)>      reject;    // 못 돌렸을 때 실패 응답
    std::chrono::steady_clock::time_point   enqueued;
};
using DbJobPtr = std::shared_ptr<DbJob>;

struct DbStats
{
    uint64_t processed      = 0;
    uint64_t avgLatencyUs   = 0;   // 큐 대기 + 실행 시간
    uint64_t maxLatencyUs   = 0;
    size_t   queueSize      = 0;
};

class DbWorkerPool
{
public:
    DbWorkerPool();
    ~DbWorkerPool();

    bool Start(const ServerConfig& config);
    void Stop();                     // 남은 작업 다 처리하고 종료
    bool Submit(DbJobPtr job);       // 큐 꽉 차면 false
    DbStats TakeStats();             // 마지막 호출 이후 통계

private:
    void Run(DbConnection* conn);

    std::mutex                                  lock_;
    std::condition_variable                     cv_;
    std::deque<DbJobPtr>                        queue_;
    bool                                        stopping_ = false;
    size_t                                      maxQueue_ = 0;
    std::vector<std::unique_ptr<DbConnection>>  connections_;
    std::vector<std::thread>                    threads_;

    std::atomic<uint64_t> processed_{ 0 };
    std::atomic<uint64_t> latencySumUs_{ 0 };
    std::atomic<uint64_t> latencyMaxUs_{ 0 };
};
