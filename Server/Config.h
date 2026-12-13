#pragma once
#include <cstdint>
#include <string>

struct DbConfig
{
    std::string host     = "127.0.0.1";
    uint16_t    port     = 3306;
    std::string user;
    std::string password;
    std::string database = "portfolio_market";
};

struct ServerConfig
{
    uint16_t port                  = 7777;
    int      workerThreads         = 0;       // 0 이면 CPU 코어 수
    int      dbThreads             = 4;
    size_t   maxDbQueue            = 10000;   // DB 작업 큐 상한 (넘으면 SERVER_BUSY)
    size_t   maxPendingPerSession  = 8;       // 세션당 대기 요청 상한
    DbConfig db;

    bool Load(const std::string& path);
};

// exe 폴더 기준 경로
std::string GetExeDirPath(const char* fileName);
