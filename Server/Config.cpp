#include "Config.h"
#include "Platform.h"

namespace
{
    std::string ReadString(const char* section, const char* key, const char* def, const std::string& path)
    {
        char buf[256] = {};
        GetPrivateProfileStringA(section, key, def, buf, sizeof(buf), path.c_str());
        return buf;
    }

    int ReadInt(const char* section, const char* key, int def, const std::string& path)
    {
        return static_cast<int>(GetPrivateProfileIntA(section, key, def, path.c_str()));
    }
}

bool ServerConfig::Load(const std::string& path)
{
    if (GetFileAttributesA(path.c_str()) == INVALID_FILE_ATTRIBUTES)
        return false;

    port                 = static_cast<uint16_t>(ReadInt("server", "port", port, path));
    workerThreads        = ReadInt("server", "worker_threads", workerThreads, path);
    maxPendingPerSession = static_cast<size_t>(ReadInt("server", "max_pending_per_session", static_cast<int>(maxPendingPerSession), path));

    dbThreads  = ReadInt("db", "threads", dbThreads, path);
    maxDbQueue = static_cast<size_t>(ReadInt("db", "max_queue", static_cast<int>(maxDbQueue), path));

    db.host     = ReadString("db", "host", db.host.c_str(), path);
    db.port     = static_cast<uint16_t>(ReadInt("db", "port", db.port, path));
    db.user     = ReadString("db", "user", "", path);
    db.password = ReadString("db", "password", "", path);
    db.database = ReadString("db", "database", db.database.c_str(), path);

    if (workerThreads <= 0)
    {
        SYSTEM_INFO si;
        GetSystemInfo(&si);
        workerThreads = static_cast<int>(si.dwNumberOfProcessors);
    }
    if (dbThreads <= 0)
        dbThreads = 1;

    return !db.user.empty();
}

std::string GetExeDirPath(const char* fileName)
{
    char path[MAX_PATH] = {};
    GetModuleFileNameA(nullptr, path, MAX_PATH);
    std::string dir(path);
    const size_t pos = dir.find_last_of("\\/");
    if (pos != std::string::npos)
        dir.resize(pos + 1);
    return dir + fileName;
}
