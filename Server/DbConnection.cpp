#include "DbConnection.h"
#include "Logger.h"
#include <errmsg.h>
#include <mysqld_error.h>

// ---- Statement ----

Statement::Statement(DbConnection& owner, MYSQL_STMT* stmt)
    : owner_(owner), stmt_(stmt)
{
}

Statement::~Statement()
{
    if (stmt_ != nullptr)
        mysql_stmt_close(stmt_);
}

Statement& Statement::Bind(int64_t value)
{
    params_.push_back(value);
    return *this;
}

void Statement::Reset()
{
    params_.clear();
    results_.clear();
    resultIndex_ = 0;
    rowIndex_    = 0;
}

bool Statement::Execute()
{
    results_.clear();
    resultIndex_ = 0;
    rowIndex_    = 0;

    const unsigned long paramCount = mysql_stmt_param_count(stmt_);
    if (paramCount != params_.size())
    {
        owner_.SetError(0, "parameter count mismatch");
        return false;
    }

    paramBinds_.assign(params_.size(), MYSQL_BIND{});
    for (size_t i = 0; i < params_.size(); ++i)
    {
        paramBinds_[i].buffer_type = MYSQL_TYPE_LONGLONG;
        paramBinds_[i].buffer      = &params_[i];
    }

    if (!paramBinds_.empty() && mysql_stmt_bind_param(stmt_, paramBinds_.data()) != 0)
    {
        owner_.SetError(mysql_stmt_errno(stmt_), mysql_stmt_error(stmt_));
        return false;
    }

    if (mysql_stmt_execute(stmt_) != 0)
    {
        owner_.SetError(mysql_stmt_errno(stmt_), mysql_stmt_error(stmt_));
        return false;
    }

    // 결과 셋 → 상태 결과 순으로 옴. next_result 가 -1 이면 끝
    for (;;)
    {
        if (mysql_stmt_field_count(stmt_) > 0 && !ReadResultSet())
        {
            Drain();
            return false;
        }

        const int rc = mysql_stmt_next_result(stmt_);
        if (rc == -1)
            break;
        if (rc > 0)   // 결과 셋 보낸 뒤에 프로시저 안에서 에러 (SIGNAL, 데드락 등)
        {
            owner_.SetError(mysql_stmt_errno(stmt_), mysql_stmt_error(stmt_));
            return false;
        }
    }
    return true;
}

bool Statement::ReadResultSet()
{
    // 결과도 전부 BIGINT 로 받음
    const unsigned int fieldCount = mysql_stmt_field_count(stmt_);
    std::vector<int64_t>    columns(fieldCount, 0);
    std::unique_ptr<bool[]> nullFlags(new bool[fieldCount]());   // vector<bool> 은 포인터를 못 줘서 배열로
    std::vector<MYSQL_BIND> binds(fieldCount, MYSQL_BIND{});
    for (unsigned int i = 0; i < fieldCount; ++i)
    {
        binds[i].buffer_type = MYSQL_TYPE_LONGLONG;
        binds[i].buffer      = &columns[i];
        binds[i].is_null     = &nullFlags[i];
    }

    if (mysql_stmt_bind_result(stmt_, binds.data()) != 0 ||
        mysql_stmt_store_result(stmt_) != 0)
    {
        owner_.SetError(mysql_stmt_errno(stmt_), mysql_stmt_error(stmt_));
        return false;
    }

    Rows rows;
    for (;;)
    {
        const int rc = mysql_stmt_fetch(stmt_);
        if (rc == MYSQL_NO_DATA)
            break;
        if (rc != 0 && rc != MYSQL_DATA_TRUNCATED)
        {
            owner_.SetError(mysql_stmt_errno(stmt_), mysql_stmt_error(stmt_));
            return false;
        }

        std::vector<int64_t> row(fieldCount);
        for (unsigned int i = 0; i < fieldCount; ++i)
            row[i] = nullFlags[i] ? 0 : columns[i];
        rows.push_back(std::move(row));
    }

    mysql_stmt_free_result(stmt_);
    results_.push_back(std::move(rows));
    return true;
}

void Statement::Drain()
{
    mysql_stmt_free_result(stmt_);
    while (mysql_stmt_next_result(stmt_) == 0)
    {
        if (mysql_stmt_field_count(stmt_) > 0)
        {
            mysql_stmt_store_result(stmt_);
            mysql_stmt_free_result(stmt_);
        }
    }
}

bool Statement::Fetch(std::vector<int64_t>& row)
{
    if (resultIndex_ >= results_.size() || rowIndex_ >= results_[resultIndex_].size())
        return false;

    row = results_[resultIndex_][rowIndex_];
    ++rowIndex_;
    return true;
}

bool Statement::NextResult()
{
    if (resultIndex_ + 1 >= results_.size())
        return false;

    ++resultIndex_;
    rowIndex_ = 0;
    return true;
}

// ---- DbConnection ----

DbConnection::~DbConnection()
{
    Close();
}

void DbConnection::Close()
{
    stmts_.clear();   // stmt 먼저 닫아야 함
    if (mysql_ != nullptr)
    {
        mysql_close(mysql_);
        mysql_ = nullptr;
    }
}

bool DbConnection::Connect(const DbConfig& config)
{
    Close();
    config_ = config;

    mysql_ = mysql_init(nullptr);
    if (mysql_ == nullptr)
    {
        SetError(0, "mysql_init failed");
        return false;
    }

    unsigned int timeoutSec = 5;
    mysql_options(mysql_, MYSQL_OPT_CONNECT_TIMEOUT, &timeoutSec);
    mysql_options(mysql_, MYSQL_SET_CHARSET_NAME, "utf8mb4");

    if (mysql_real_connect(mysql_, config.host.c_str(), config.user.c_str(), config.password.c_str(),
                           config.database.c_str(), config.port, nullptr, CLIENT_MULTI_RESULTS) == nullptr)
    {
        SetError(mysql_errno(mysql_), mysql_error(mysql_));
        Log("[db] connect failed: (%u) %s", lastErrno_, lastError_.c_str());
        Close();
        return false;
    }

    // RC: 갭 락이 덜 잡혀서 INSERT 랑 덜 부딪힘
    if (!Query("SET SESSION TRANSACTION ISOLATION LEVEL READ COMMITTED") ||
        !Query("SET autocommit = 1"))
    {
        Close();
        return false;
    }

    lastErrno_ = 0;
    lastError_.clear();
    return true;
}

bool DbConnection::EnsureConnected()
{
    if (mysql_ != nullptr && !IsConnectionError())
        return true;

    Log("[db] reconnecting... (last error %u)", lastErrno_);
    return Connect(config_);
}

Statement* DbConnection::Stmt(const char* sql)
{
    auto it = stmts_.find(sql);
    if (it != stmts_.end())
    {
        it->second->Reset();
        return it->second.get();
    }

    if (mysql_ == nullptr)
    {
        SetError(CR_SERVER_GONE_ERROR, "not connected");
        return nullptr;
    }

    MYSQL_STMT* raw = mysql_stmt_init(mysql_);
    if (raw == nullptr)
    {
        SetError(mysql_errno(mysql_), mysql_error(mysql_));
        return nullptr;
    }
    if (mysql_stmt_prepare(raw, sql, static_cast<unsigned long>(strlen(sql))) != 0)
    {
        SetError(mysql_stmt_errno(raw), mysql_stmt_error(raw));
        Log("[db] prepare failed: (%u) %s / %s", lastErrno_, lastError_.c_str(), sql);
        mysql_stmt_close(raw);
        return nullptr;
    }

    auto stmt = std::make_unique<Statement>(*this, raw);
    Statement* result = stmt.get();
    stmts_.emplace(sql, std::move(stmt));
    return result;
}

bool DbConnection::Query(const char* sql)
{
    if (mysql_ == nullptr)
    {
        SetError(CR_SERVER_GONE_ERROR, "not connected");
        return false;
    }
    if (mysql_query(mysql_, sql) != 0)
    {
        SetError(mysql_errno(mysql_), mysql_error(mysql_));
        return false;
    }
    return true;
}

void DbConnection::SetError(unsigned err, const char* msg)
{
    lastErrno_ = err;
    lastError_ = msg != nullptr ? msg : "";
}

bool DbConnection::IsRetryableError() const
{
    return lastErrno_ == ER_LOCK_DEADLOCK || lastErrno_ == ER_LOCK_WAIT_TIMEOUT;
}

bool DbConnection::IsConnectionError() const
{
    return lastErrno_ == CR_SERVER_GONE_ERROR || lastErrno_ == CR_SERVER_LOST ||
           lastErrno_ == CR_CONNECTION_ERROR  || lastErrno_ == CR_CONN_HOST_ERROR;
}
