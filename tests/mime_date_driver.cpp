// Test-only clock/fault injection at link time; no application API changes.
#include "core/mime/MimeFileBuilder.h"
#include <clocale>
#include <cstdarg>
#include <cstdio>
#include <ctime>
#include <iostream>
#include <limits>
#include <memory>
#include <string>

static std::string mode;
static const std::time_t fixedTime = 1795336560; // 2026-11-22 08:36:00 UTC

extern "C" std::time_t __wrap_time(std::time_t* result)
{
    const std::time_t value = mode == "time-error" ? std::time_t(-1) : fixedTime;
    if (result) *result = value;
    return value;
}

extern "C" std::tm* __real_gmtime_r(const std::time_t*, std::tm*);
extern "C" std::tm* __wrap_gmtime_r(const std::time_t* value, std::tm* result)
{
    if (mode == "utc-error") return nullptr;
    if (!__real_gmtime_r(value, result)) return nullptr;
    if (mode == "weekday-negative") result->tm_wday = -1;
    if (mode == "weekday-overflow") result->tm_wday = 7;
    if (mode == "month-negative") result->tm_mon = -1;
    if (mode == "month-overflow") result->tm_mon = 12;
    if (mode == "day-zero") result->tm_mday = 0;
    if (mode == "day-overflow") result->tm_mday = 32;
    if (mode == "hour-negative") result->tm_hour = -1;
    if (mode == "hour-overflow") result->tm_hour = 24;
    if (mode == "minute-negative") result->tm_min = -1;
    if (mode == "minute-overflow") result->tm_min = 60;
    if (mode == "second-negative") result->tm_sec = -1;
    if (mode == "second-overflow") result->tm_sec = 61;
    if (mode == "year-negative") result->tm_year = -1;
    if (mode == "year-overflow") result->tm_year = std::numeric_limits<int>::max();
    return result;
}

extern "C" int __wrap_snprintf(char* buffer, size_t size, const char* format, ...)
{
    if (mode == "format-error") return -1;
    if (mode == "format-empty") return 0;
    if (mode == "format-truncated") return static_cast<int>(size);
    va_list args;
    va_start(args, format);
    const int written = std::vsnprintf(buffer, size, format, args);
    va_end(args);
    return written;
}

int main(int argc, char** argv)
{
    if (argc != 2) return 2;
    mode = argv[1];
    const char* locale = std::setlocale(LC_ALL, ""); // Same initialization as main.cpp.
    if (!locale) { std::cerr << "Locale unavailable\n"; return 77; }
    const std::string before = locale;
    std::unique_ptr<FILE, decltype(&std::fclose)> file(std::tmpfile(), &std::fclose);
    if (!file) return 2;
    EmailMessage message;
    message.from = "sender@example.invalid";
    message.to = "recipient@example.invalid";
    message.subject = "Synthetic Date regression";
    message.body = "Synthetic body";
    std::string error = "stale error";
    const bool ok = MimeFileBuilder::buildToStream(message, file.get(), error);
    if (before != std::setlocale(LC_ALL, nullptr)) {
        std::cerr << "Global locale changed\n";
        return 2;
    }
    if ((ok && !error.empty()) || (!ok && error.empty())) return 2;
    if (!ok) std::cerr << "ERROR: " << error << '\n';
    if (std::fflush(file.get()) != 0 || ::fseeko(file.get(), 0, SEEK_SET) != 0) return 2;
    char buffer[1024];
    size_t read;
    while ((read = std::fread(buffer, 1, sizeof(buffer), file.get())) != 0)
        std::cout.write(buffer, read);
    if (std::ferror(file.get())) return 2;
    return ok ? 0 : 1;
}
