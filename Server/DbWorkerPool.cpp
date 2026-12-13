#include "DbWorkerPool.h"
#include "DbConnection.h"
#include "Logger.h"
#include "Session.h"
#include <exception>

DbWorkerPool::DbWorkerPool() = default;

DbWorkerPool::~DbWorkerPool()
{
    Stop();
}

bool DbWorkerPool::Start(const ServerConfig& config)
{
    maxQueue_ = config.maxDbQueue;

    // 연결은 미리 만들어 둠. 설정 틀렸으면 여기서 바로 실패
    for (int i = 0; i < config.dbThreads; ++i)
    {
        auto conn = std::make_unique<DbConnection>();
        if (!conn->Connect(config.db))
            return false;
        connections_.push_back(std::move(conn));
    }

    for (auto& conn : connections_)
        threads_.emplace_back(&DbWorkerPool::Run, this, conn.get());

    Log("[db] %d worker threads started", config.dbThreads);
    return true;
}

void DbWorkerPool::Stop()
{
    {
        std::lock_guard<std::mutex> lock(lock_);
        stopping_ = true;
    }
    cv_.notify_all();

    for (auto& t : threads_)
        if (t.joinable())
            t.join();
    threads_.clear();
    connections_.clear();
}

bool DbWorkerPool::Submit(DbJobPtr job)
{
    job->enqueued = std::chrono::steady_clock::now();
    {
        std::lock_guard<std::mutex> lock(lock_);
        if (stopping_ || queue_.size() >= maxQueue_)
            return false;
        queue_.push_back(std::move(job));
    }
    cv_.notify_one();
    return true;
}

void DbWorkerPool::Run(DbConnection* conn)
{
    for (;;)
    {
        DbJobPtr job;
        {
            std::unique_lock<std::mutex> lock(lock_);
            cv_.wait(lock, [this] { return stopping_ || !queue_.empty(); });
            if (queue_.empty())
                return;   // stopping_ 이고 남은 작업도 없음
            job = std::move(queue_.front());
            queue_.pop_front();
        }

        if (!conn->EnsureConnected())
        {
            job->reject(proto::Result::DB_ERROR);
        }
        else
        {
            try
            {
                job->execute(*conn);
            }
            catch (const std::exception& e)
            {
                Log("[db] job '%s' exception: %s", job->name, e.what());
                job->reject(proto::Result::DB_ERROR);
            }
        }

        const auto elapsed = std::chrono::duration_cast<std::chrono::microseconds>(
            std::chrono::steady_clock::now() - job->enqueued).count();
        const uint64_t us = static_cast<uint64_t>(elapsed);
        processed_.fetch_add(1, std::memory_order_relaxed);
        latencySumUs_.fetch_add(us, std::memory_order_relaxed);
        uint64_t prevMax = latencyMaxUs_.load(std::memory_order_relaxed);
        while (us > prevMax && !latencyMaxUs_.compare_exchange_weak(prevMax, us))
        {
        }

        // 이 세션 대기열 다음 거 진행
        job->session->OnJobDone();
    }
}

DbStats DbWorkerPool::TakeStats()
{
    DbStats s;
    s.processed    = processed_.exchange(0);
    const uint64_t sum = latencySumUs_.exchange(0);
    s.maxLatencyUs = latencyMaxUs_.exchange(0);
    s.avgLatencyUs = s.processed > 0 ? sum / s.processed : 0;
    {
        std::lock_guard<std::mutex> lock(lock_);
        s.queueSize = queue_.size();
    }
    return s;
}
