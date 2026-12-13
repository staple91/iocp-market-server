#include "Config.h"
#include "Logger.h"
#include "Server.h"
#include <chrono>
#include <iostream>
#include <string>
#include <thread>

namespace
{
    HANDLE g_quitEvent = nullptr;

    BOOL WINAPI OnConsoleCtrl(DWORD type)
    {
        if (type == CTRL_C_EVENT || type == CTRL_BREAK_EVENT || type == CTRL_CLOSE_EVENT)
        {
            SetEvent(g_quitEvent);
            return TRUE;
        }
        return FALSE;
    }
}

int main()
{
    ServerConfig config;
    const std::string path = GetExeDirPath("server.ini");
    if (!config.Load(path))
    {
        Log("[main] failed to load %s (copy config/server.ini.example to config/server.ini)", path.c_str());
        return 1;
    }

    Server server;
    if (!server.Start(config))
    {
        server.Stop();
        return 1;
    }

    g_quitEvent = CreateEventA(nullptr, TRUE, FALSE, nullptr);
    SetConsoleCtrlHandler(OnConsoleCtrl, TRUE);

    // quit / stat. 백그라운드로 띄우면 stdin 이 바로 EOF 라서 그땐 Ctrl+C 로만 끔
    std::thread inputThread([&server]
    {
        std::string line;
        while (std::getline(std::cin, line))
        {
            if (line == "quit")
            {
                SetEvent(g_quitEvent);
                return;
            }
            if (line == "stat")
                server.PrintStats();
        }
    });
    inputThread.detach();

    Log("[main] type 'quit' or press Ctrl+C to stop");

    // 5초마다 처리량 출력
    while (WaitForSingleObject(g_quitEvent, 5000) == WAIT_TIMEOUT)
        server.PrintStats();

    server.Stop();
    CloseHandle(g_quitEvent);
    return 0;
}
