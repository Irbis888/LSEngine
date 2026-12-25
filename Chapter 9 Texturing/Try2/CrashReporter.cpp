#include "CrashReporter.h"

#include <Windows.h>
#include <DbgHelp.h>
#include <objbase.h>
#include <nlohmann/json.hpp>

#include <cstdio>
#include <filesystem>
#include <stdexcept>

#pragma comment(lib, "Dbghelp.lib")
#pragma comment(lib, "Ole32.lib")

#ifndef LSENGINE_BUILD_ID
#define LSENGINE_BUILD_ID "local-unstamped"
#endif

#ifndef LSENGINE_COMMIT_SHA
#define LSENGINE_COMMIT_SHA ""
#endif

namespace
{
    namespace fs = std::filesystem;

    struct CrashSession
    {
        HANDLE log = INVALID_HANDLE_VALUE;
        HANDLE wake = nullptr;
        HANDLE worker = nullptr;
        LPTOP_LEVEL_EXCEPTION_FILTER previousFilter = nullptr;
        volatile LONG reported = 0;
        EXCEPTION_POINTERS* exception = nullptr;
        DWORD threadId = 0;
        SYSTEMTIME crashTime{};
        fs::path liveLogPath;
        fs::path reportPath;
        fs::path dumpPath;
        fs::path reportLogPath;
        fs::path metadataPath;
        std::string metadataPrefix;
    };

    CrashSession session;

    nlohmann::json BuildInfo()
    {
        return {{"buildId", LSENGINE_BUILD_ID}, {"commitSha", LSENGINE_COMMIT_SHA}};
    }

    std::wstring EnvironmentVariable(const wchar_t* name)
    {
        const DWORD size = GetEnvironmentVariableW(name, nullptr, 0);
        std::wstring value(size, L'\0');
        if (size == 0)
        {
            return {};
        }
        const DWORD length = GetEnvironmentVariableW(name, value.data(), size);
        if (length >= size)
        {
            return {};
        }
        value.resize(length);
        return value;
    }

    void FormatUtc(const SYSTEMTIME& time, char (&timestamp)[32]) noexcept
    {
        std::snprintf(timestamp, sizeof(timestamp), "%04u-%02u-%02uT%02u:%02u:%02u.%03uZ",
            unsigned(time.wYear), unsigned(time.wMonth), unsigned(time.wDay), unsigned(time.wHour),
            unsigned(time.wMinute), unsigned(time.wSecond), unsigned(time.wMilliseconds));
    }

    bool WriteText(HANDLE file, std::string_view text) noexcept
    {
        DWORD written = 0;
        const auto size = static_cast<DWORD>(text.size());
        return WriteFile(file, text.data(), size, &written, nullptr) && written == size;
    }

    DWORD WINAPI SaveCrashReport(void*) noexcept
    {
        if (WaitForSingleObject(session.wake, INFINITE) != WAIT_OBJECT_0 || !session.exception)
        {
            return 0;
        }
        if (!CreateDirectoryW(session.reportPath.c_str(), nullptr))
        {
            return GetLastError();
        }

        const DWORD exceptionCode = session.exception->ExceptionRecord->ExceptionCode;
        const HANDLE dump = CreateFileW(session.dumpPath.c_str(), GENERIC_WRITE, FILE_SHARE_READ,
            nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
        DWORD dumpError = ERROR_SUCCESS;
        if (dump != INVALID_HANDLE_VALUE)
        {
            MINIDUMP_EXCEPTION_INFORMATION information{};
            information.ThreadId = session.threadId;
            information.ExceptionPointers = session.exception;
            information.ClientPointers = FALSE;
            const auto dumpType = static_cast<MINIDUMP_TYPE>(MiniDumpNormal | MiniDumpWithThreadInfo);
            if (!MiniDumpWriteDump(GetCurrentProcess(), GetCurrentProcessId(), dump, dumpType,
                &information, nullptr, nullptr))
            {
                dumpError = GetLastError();
            }
            CloseHandle(dump);
            if (dumpError != ERROR_SUCCESS)
            {
                DeleteFileW(session.dumpPath.c_str());
            }
        }
        else
        {
            dumpError = GetLastError();
        }

        const BOOL logCopied = CopyFileW(session.liveLogPath.c_str(), session.reportLogPath.c_str(), TRUE);
        const DWORD logError = logCopied ? ERROR_SUCCESS : GetLastError();
        if (logCopied)
        {
            DeleteFileW(session.liveLogPath.c_str());
        }

        const HANDLE metadata = CreateFileW(session.metadataPath.c_str(), GENERIC_WRITE, FILE_SHARE_READ,
            nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (metadata != INVALID_HANDLE_VALUE)
        {
            char timestamp[32]{};
            FormatUtc(session.crashTime, timestamp);
            char fields[320]{};
            const int length = std::snprintf(fields, sizeof(fields),
                ",\"timestampUtc\":\"%s\",\"processId\":%lu,\"threadId\":%lu,"
                "\"exceptionCode\":\"0x%08lX\",\"dumpError\":%lu,\"logError\":%lu}\n",
                timestamp, GetCurrentProcessId(), session.threadId, exceptionCode, dumpError, logError);
            if (length > 0 && static_cast<size_t>(length) < sizeof(fields))
            {
                WriteText(metadata, session.metadataPrefix);
                WriteText(metadata, std::string_view(fields, static_cast<size_t>(length)));
            }
            CloseHandle(metadata);
        }
        return dumpError;
    }

    LONG WINAPI HandleUnhandledException(EXCEPTION_POINTERS* exception) noexcept
    {
        if (InterlockedCompareExchange(&session.reported, 1, 0) == 0)
        {
            session.exception = exception;
            session.threadId = GetCurrentThreadId();
            GetSystemTime(&session.crashTime);
            SetEvent(session.wake);
        }
        WaitForSingleObject(session.worker, 20000);
        TerminateProcess(GetCurrentProcess(), exception->ExceptionRecord->ExceptionCode);
        return EXCEPTION_EXECUTE_HANDLER;
    }

    void CloseSession() noexcept
    {
        if (session.worker)
        {
            SetUnhandledExceptionFilter(session.previousFilter);
            SetEvent(session.wake);
            WaitForSingleObject(session.worker, INFINITE);
            CloseHandle(session.worker);
            session.worker = nullptr;
        }
        if (session.wake)
        {
            CloseHandle(session.wake);
            session.wake = nullptr;
        }
        if (session.log != INVALID_HANDLE_VALUE)
        {
            CloseHandle(session.log);
            session.log = INVALID_HANDLE_VALUE;
            DeleteFileW(session.liveLogPath.c_str());
        }
    }
}

std::string CrashReporter::BuildInfoJson()
{
    return BuildInfo().dump();
}

CrashReporter::Session::Session() noexcept
{
    try
    {
        fs::path root = EnvironmentVariable(L"LSENGINE_DIAGNOSTICS_ROOT");
        if (root.empty())
        {
            root = EnvironmentVariable(L"LOCALAPPDATA");
            if (root.empty())
            {
                root = fs::temp_directory_path();
            }
            root /= L"LSEngine";
        }
        root = fs::absolute(root);
        const auto reportRoot = root / L"CrashReports";
        const auto logRoot = root / L"RunLogs";
        fs::create_directories(reportRoot);
        fs::create_directories(logRoot);

        GUID guid{};
        wchar_t guidText[40]{};
        if (FAILED(CoCreateGuid(&guid)) || StringFromGUID2(guid, guidText, ARRAYSIZE(guidText)) == 0)
        {
            throw std::runtime_error("Could not assign a diagnostic session ID");
        }
        const std::wstring reportId(guidText + 1, 36);
        session.reportPath = reportRoot / reportId;
        session.dumpPath = session.reportPath / L"crash.dmp";
        session.reportLogPath = session.reportPath / L"session.log";
        session.metadataPath = session.reportPath / L"report.json";
        session.liveLogPath = logRoot / (reportId + L".log");
        auto metadata = BuildInfo();
        metadata["reportId"] = fs::path(reportId).string();
        session.metadataPrefix = metadata.dump();
        session.metadataPrefix.pop_back();

        session.log = CreateFileW(session.liveLogPath.c_str(), FILE_APPEND_DATA,
            FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
            CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (session.log == INVALID_HANDLE_VALUE)
        {
            throw std::runtime_error("Could not open session log");
        }
        session.wake = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        if (!session.wake)
        {
            throw std::runtime_error("Could not create crash notification event");
        }
        session.worker = CreateThread(nullptr, 0, SaveCrashReport, nullptr, 0, nullptr);
        if (!session.worker)
        {
            throw std::runtime_error("Could not start crash report thread");
        }
        session.previousFilter = SetUnhandledExceptionFilter(HandleUnhandledException);
        Record("Startup", BuildInfoJson());
    }
    catch (const std::exception& error)
    {
        std::fprintf(stderr, "Crash reporter unavailable: %s\n", error.what());
        CloseSession();
    }
}

CrashReporter::Session::~Session()
{
    CloseSession();
}

void CrashReporter::Record(std::string_view event, std::string_view detail) noexcept
{
    if (session.log == INVALID_HANDLE_VALUE)
    {
        return;
    }
    try
    {
        SYSTEMTIME time{};
        GetSystemTime(&time);
        char timestamp[32]{};
        FormatUtc(time, timestamp);
        std::string line(timestamp);
        line.append(" ").append(event);
        if (!detail.empty())
        {
            line.append(": ").append(detail);
        }
        line += '\n';
        WriteText(session.log, line);
    }
    catch (...)
    {
        // Logging is best effort during normal operation.
    }
}

__declspec(noinline) void CrashReporter::TestAccessViolation() noexcept
{
    Record("Test crash", "Access violation");
    const ULONG_PTR accessDetails[] = {0, 0};
    RaiseException(EXCEPTION_ACCESS_VIOLATION, EXCEPTION_NONCONTINUABLE, ARRAYSIZE(accessDetails), accessDetails);
    TerminateProcess(GetCurrentProcess(), EXCEPTION_ACCESS_VIOLATION);
}

__declspec(noinline) void CrashReporter::TestDivideByZero() noexcept
{
    Record("Test crash", "Integer divide by zero");
    RaiseException(EXCEPTION_INT_DIVIDE_BY_ZERO, EXCEPTION_NONCONTINUABLE, 0, nullptr);
    TerminateProcess(GetCurrentProcess(), EXCEPTION_INT_DIVIDE_BY_ZERO);
}

__declspec(noinline) void CrashReporter::TestAssertionFailure() noexcept
{
    Record("Test crash", "Assertion failure");
    RaiseException(STATUS_ASSERTION_FAILURE, EXCEPTION_NONCONTINUABLE, 0, nullptr);
    TerminateProcess(GetCurrentProcess(), STATUS_ASSERTION_FAILURE);
}
