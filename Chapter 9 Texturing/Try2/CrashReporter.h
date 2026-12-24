#pragma once

#include <string>
#include <string_view>

namespace CrashReporter
{
    class Session
    {
    public:
        Session() noexcept;
        ~Session();

        Session(const Session&) = delete;
        Session& operator=(const Session&) = delete;
    };

    std::string BuildInfoJson();
    void Record(std::string_view event, std::string_view detail = {}) noexcept;
    void TestAccessViolation() noexcept;
    void TestDivideByZero() noexcept;
    void TestAssertionFailure() noexcept;
}
