#pragma once
#include "Platform.h"
#include "Config.h"
#include <mysql.h>
#include <cstdint>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

class DbConnection;

// prepared statement 래퍼. 여기선 CALL sp_xxx(?, ...) 로만 씀
// 파라미터/컬럼이 전부 정수라 BIGINT 로만 바인딩
//
// 프로시저는 결과 셋 여러 개 + 마지막에 상태 결과가 따라옴.
// 그걸 안 비우고 COMMIT 같은 다음 쿼리를 날리면 2014(Commands out of sync)라
// Execute 에서 결과 셋을 전부 메모리로 읽어 두고 끝냄 (많아야 수백 행)
class Statement
{
public:
    Statement(DbConnection& owner, MYSQL_STMT* stmt);
    ~Statement();
    Statement(const Statement&) = delete;
    Statement& operator=(const Statement&) = delete;

    Statement& Bind(int64_t value);
    bool       Execute();
    bool       Fetch(std::vector<int64_t>& row);   // 현재 결과 셋의 다음 행. 없으면 false
    bool       NextResult();                      // 다음 결과 셋으로. 없으면 false
    void       Reset();                           // 파라미터, 이전 결과 정리

private:
    bool ReadResultSet();
    void Drain();                                 // 실패했을 때 남은 결과 버림

    using Rows = std::vector<std::vector<int64_t>>;

    DbConnection&           owner_;
    MYSQL_STMT*             stmt_;
    std::vector<int64_t>    params_;
    std::vector<MYSQL_BIND> paramBinds_;
    std::vector<Rows>       results_;
    size_t                  resultIndex_ = 0;
    size_t                  rowIndex_    = 0;
};

// DB 스레드 전용 연결 (공유 안 함)
class DbConnection
{
public:
    DbConnection() = default;
    ~DbConnection();
    DbConnection(const DbConnection&) = delete;
    DbConnection& operator=(const DbConnection&) = delete;

    bool Connect(const DbConfig& config);
    bool EnsureConnected();     // 직전 오류가 연결 끊김이면 재연결

    // 캐시된 stmt 를 파라미터 비워서 돌려줌. 실패하면 nullptr
    Statement* Stmt(const char* sql);

    unsigned    LastErrno() const { return lastErrno_; }
    const std::string& LastError() const { return lastError_; }
    void        SetError(unsigned err, const char* msg);
    bool        IsRetryableError() const;   // 1213 데드락, 1205 락 대기 초과
    bool        IsConnectionError() const;

    MYSQL* Handle() { return mysql_; }

private:
    bool Query(const char* sql);
    void Close();

    MYSQL*      mysql_ = nullptr;
    DbConfig    config_;
    unsigned    lastErrno_ = 0;
    std::string lastError_;
    std::unordered_map<std::string, std::unique_ptr<Statement>> stmts_;
};
