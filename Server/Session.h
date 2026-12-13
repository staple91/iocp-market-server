#pragma once
#include "Platform.h"
#include "DbWorkerPool.h"
#include <atomic>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

class Server;
class Session;

enum class IoType { Recv, Send };

// OVERLAPPED + 타입 + owner.
// owner 가 I/O 걸린 동안 세션을 잡고 있음
struct IoContext
{
    OVERLAPPED               overlapped{};
    IoType                   type;
    std::shared_ptr<Session> owner;

    explicit IoContext(IoType t) : type(t) {}
};

class Session : public std::enable_shared_from_this<Session>
{
public:
    Session(Server& server, SOCKET socket, uint64_t id, std::string address);
    ~Session();

    bool Start();                                       // 첫 수신 등록
    void OnIoComplete(IoContext* ctx, bool ok, DWORD bytes);
    void Disconnect(const char* reason);

    // IOCP 워커, DB 스레드 어디서 불러도 됨
    void Send(const void* data, size_t size);
    template <typename T> void SendPacket(const T& packet) { Send(&packet, sizeof(packet)); }

    // 세션당 DB 작업은 하나씩. 나머지는 대기열
    void RunJob(DbJobPtr job);
    void OnJobDone();

    uint64_t Id() const              { return id_; }
    int64_t  AccountId() const       { return accountId_.load(); }
    void     SetAccountId(int64_t v) { accountId_.store(v); }
    bool     IsConnected() const     { return connected_.load(); }
    const std::string& Address() const { return address_; }

private:
    void PostRecv();
    void OnRecv(bool ok, DWORD bytes);
    bool ProcessPackets();
    void PostSendLocked();              // sendLock_ 잡고 호출할 것
    void OnSend(bool ok, DWORD bytes);

    static constexpr size_t kRecvBufferSize   = 64 * 1024;
    static constexpr size_t kMaxSendQueue     = 1024;   // 안 읽는 클라 끊는 기준

    Server&               server_;
    SOCKET                socket_;
    const uint64_t        id_;
    const std::string     address_;
    std::atomic<bool>     connected_{ true };
    std::atomic<int64_t>  accountId_{ 0 };

    // 수신: WSARecv 는 항상 1개라 락 없음
    IoContext             recvCtx_{ IoType::Recv };
    std::vector<char>     recvBuf_;
    size_t                recvRead_  = 0;
    size_t                recvWrite_ = 0;

    // 송신: WSASend 는 1개만. 보내는 중에 온 건 큐에 쌓아 뒀다가 이어서
    IoContext                       sendCtx_{ IoType::Send };
    std::mutex                      sendLock_;
    std::vector<std::vector<char>>  sendQueue_;
    std::vector<std::vector<char>>  sendingList_;
    std::vector<WSABUF>             wsaBufs_;
    bool                            sending_ = false;

    // DB 작업 순서
    std::mutex            jobLock_;
    bool                  jobRunning_ = false;
    std::deque<DbJobPtr>  pendingJobs_;
};
