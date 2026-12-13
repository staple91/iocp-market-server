#include "Session.h"
#include "Logger.h"
#include "Protocol.h"
#include "Server.h"
#include <cstring>

Session::Session(Server& server, SOCKET socket, uint64_t id, std::string address)
    : server_(server), socket_(socket), id_(id), address_(std::move(address)), recvBuf_(kRecvBufferSize)
{
}

Session::~Session()
{
    // 소켓은 세션이 진짜 해제될 때 닫음.
    // Disconnect 에서 바로 닫으면 핸들 번호가 재사용돼서 다른 스레드가 남의 소켓에 Send 할 수 있음
    if (socket_ != INVALID_SOCKET)
        closesocket(socket_);
}

bool Session::Start()
{
    PostRecv();
    return IsConnected();
}

void Session::Disconnect(const char* reason)
{
    if (!connected_.exchange(false))
        return;

    Log("[session %llu] disconnect (%s) account=%lld", id_, reason, AccountId());

    // 걸린 I/O 취소 → 실패 완료로 돌아오면서 owner 가 풀림
    shutdown(socket_, SD_BOTH);
    CancelIoEx(reinterpret_cast<HANDLE>(socket_), nullptr);

    server_.OnSessionClosed(shared_from_this());
}

void Session::OnIoComplete(IoContext* ctx, bool ok, DWORD bytes)
{
    if (ctx->type == IoType::Recv)
        OnRecv(ok, bytes);
    else
        OnSend(ok, bytes);
}

// ---- 수신 ----

void Session::PostRecv()
{
    if (!IsConnected())
        return;

    WSABUF buf;
    buf.buf = recvBuf_.data() + recvWrite_;
    buf.len = static_cast<ULONG>(recvBuf_.size() - recvWrite_);

    DWORD flags = 0;
    recvCtx_.overlapped = OVERLAPPED{};
    recvCtx_.owner = shared_from_this();

    if (WSARecv(socket_, &buf, 1, nullptr, &flags, &recvCtx_.overlapped, nullptr) == SOCKET_ERROR &&
        WSAGetLastError() != WSA_IO_PENDING)
    {
        recvCtx_.owner.reset();
        Disconnect("WSARecv failed");
    }
}

void Session::OnRecv(bool ok, DWORD bytes)
{
    if (!ok || bytes == 0)
    {
        Disconnect(ok ? "closed by peer" : "recv error");
        return;
    }

    recvWrite_ += bytes;

    if (!ProcessPackets())
    {
        Disconnect("invalid packet");
        return;
    }

    PostRecv();
}

// TCP 라 잘려서 오거나 붙어서 옴.
// size 만큼 모일 때마다 하나씩 처리하고 남은 조각은 앞으로 당김
bool Session::ProcessPackets()
{
    using proto::PacketHeader;

    for (;;)
    {
        const size_t available = recvWrite_ - recvRead_;
        if (available < sizeof(PacketHeader))
            break;

        PacketHeader header;
        std::memcpy(&header, recvBuf_.data() + recvRead_, sizeof(header));

        if (header.size < sizeof(PacketHeader) || header.size > proto::kMaxPacketSize)
            return false;
        if (available < header.size)
            break;

        if (!server_.Handler().Dispatch(*this, recvBuf_.data() + recvRead_, header.size))
            return false;

        recvRead_ += header.size;
    }

    if (recvRead_ == recvWrite_)
    {
        recvRead_ = recvWrite_ = 0;
    }
    else if (recvRead_ > 0)
    {
        std::memmove(recvBuf_.data(), recvBuf_.data() + recvRead_, recvWrite_ - recvRead_);
        recvWrite_ -= recvRead_;
        recvRead_ = 0;
    }
    return true;
}

// ---- 송신 ----

void Session::Send(const void* data, size_t size)
{
    if (!IsConnected())
        return;

    bool overflow = false;
    {
        std::lock_guard<std::mutex> lock(sendLock_);
        if (sendQueue_.size() >= kMaxSendQueue)
        {
            overflow = true;
        }
        else
        {
            const char* p = static_cast<const char*>(data);
            sendQueue_.emplace_back(p, p + size);
            if (!sending_)
                PostSendLocked();
        }
    }

    if (overflow)
        Disconnect("send queue overflow");
}

void Session::PostSendLocked()
{
    if (!IsConnected())
    {
        sendQueue_.clear();
        return;
    }

    // 쌓인 걸 WSASend 한 번에 몰아서
    sendingList_.swap(sendQueue_);
    wsaBufs_.clear();
    for (auto& buf : sendingList_)
    {
        WSABUF w;
        w.buf = buf.data();
        w.len = static_cast<ULONG>(buf.size());
        wsaBufs_.push_back(w);
    }

    sending_ = true;
    sendCtx_.overlapped = OVERLAPPED{};
    sendCtx_.owner = shared_from_this();

    if (WSASend(socket_, wsaBufs_.data(), static_cast<DWORD>(wsaBufs_.size()), nullptr, 0,
                &sendCtx_.overlapped, nullptr) == SOCKET_ERROR &&
        WSAGetLastError() != WSA_IO_PENDING)
    {
        sendCtx_.owner.reset();
        sending_ = false;
        sendingList_.clear();
        // 락 잡은 상태라 Disconnect 는 안 부름. shutdown 하면 수신 쪽이 실패하면서 정리됨
        shutdown(socket_, SD_BOTH);
    }
}

void Session::OnSend(bool ok, DWORD bytes)
{
    bool failed = false;
    {
        std::lock_guard<std::mutex> lock(sendLock_);

        size_t total = 0;
        for (auto& buf : sendingList_)
            total += buf.size();
        sendingList_.clear();

        // overlapped WSASend 는 정상이면 다 보내고 완료됨. 덜 보냈으면 연결 문제로 봄
        if (!ok || bytes != total)
        {
            failed = true;
            sending_ = false;
            sendQueue_.clear();
        }
        else if (!sendQueue_.empty())
        {
            PostSendLocked();
        }
        else
        {
            sending_ = false;
        }
    }

    if (failed)
        Disconnect("send error");
}

// ---- DB 작업 순서 ----

void Session::RunJob(DbJobPtr job)
{
    {
        std::lock_guard<std::mutex> lock(jobLock_);
        if (jobRunning_)
        {
            if (pendingJobs_.size() >= server_.Config().maxPendingPerSession)
            {
                job->reject(proto::Result::SERVER_BUSY);
                return;
            }
            pendingJobs_.push_back(std::move(job));
            return;
        }
        jobRunning_ = true;
    }

    if (!server_.Db().Submit(job))
    {
        job->reject(proto::Result::SERVER_BUSY);
        OnJobDone();
    }
}

void Session::OnJobDone()
{
    for (;;)
    {
        DbJobPtr next;
        {
            std::lock_guard<std::mutex> lock(jobLock_);
            if (pendingJobs_.empty())
            {
                jobRunning_ = false;
                return;
            }
            next = std::move(pendingJobs_.front());
            pendingJobs_.pop_front();
        }

        if (server_.Db().Submit(next))
            return;

        next->reject(proto::Result::SERVER_BUSY);
    }
}
