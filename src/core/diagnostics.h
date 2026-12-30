#pragma once

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <deque>
#include <filesystem>
#include <mutex>
#include <string>
#include <vector>

namespace chrome::diag {

struct RecentEvent {
    uint64_t seq = 0;
    double elapsedSec = 0.0;
    std::string tag;
    std::string message;
};

namespace detail {

struct LogState {
    std::mutex mutex;
    FILE* file = nullptr;
    std::chrono::steady_clock::time_point startTime = std::chrono::steady_clock::now();
    uint64_t nextEventSeq = 1;
    std::deque<RecentEvent> recentEvents;
    static constexpr size_t kMaxRecentEvents = 128u;
};

inline LogState& GetLogState() {
    static LogState state;
    return state;
}

inline void WriteLineLocked(FILE* f, const char* tag, const char* message) {
    if (!f || !tag || !message) {
        return;
    }
    std::fprintf(f, "[%s] %s\n", tag, message);
    std::fflush(f);
}

} // namespace detail

inline void InitLogFile(const std::filesystem::path& logPath, bool truncate = true) {
    auto& st = detail::GetLogState();
    std::lock_guard<std::mutex> lock(st.mutex);
    if (st.file != nullptr) {
        std::fclose(st.file);
        st.file = nullptr;
    }
    if (logPath.empty()) {
        return;
    }
    std::error_code ec;
    if (logPath.has_parent_path()) {
        std::filesystem::create_directories(logPath.parent_path(), ec);
    }
    st.file = std::fopen(logPath.string().c_str(), truncate ? "wb" : "ab");
    if (st.file != nullptr) {
        const std::time_t now = std::time(nullptr);
        std::tm tmLocal{};
#ifdef _WIN32
        localtime_s(&tmLocal, &now);
#else
        localtime_r(&now, &tmLocal);
#endif
        char buf[64] = {};
        std::snprintf(buf, sizeof(buf), "Session started %04d-%02d-%02d %02d:%02d:%02d",
                      tmLocal.tm_year + 1900, tmLocal.tm_mon + 1, tmLocal.tm_mday,
                      tmLocal.tm_hour, tmLocal.tm_min, tmLocal.tm_sec);
        detail::WriteLineLocked(st.file, "Chrome64", buf);
    }
}

inline void CloseLogFile() {
    auto& st = detail::GetLogState();
    std::lock_guard<std::mutex> lock(st.mutex);
    if (st.file != nullptr) {
        std::fclose(st.file);
        st.file = nullptr;
    }
}

inline void LogLine(const char* tag, const std::string& message) {
    auto& st = detail::GetLogState();
    std::lock_guard<std::mutex> lock(st.mutex);
    detail::WriteLineLocked(st.file, tag, message.c_str());
}

inline void RecordEvent(const char* tag, const std::string& message) {
    if (!tag) {
        return;
    }
    auto& st = detail::GetLogState();
    std::lock_guard<std::mutex> lock(st.mutex);
    const double elapsed =
        std::chrono::duration<double>(std::chrono::steady_clock::now() - st.startTime).count();
    if (st.recentEvents.size() >= detail::LogState::kMaxRecentEvents) {
        st.recentEvents.pop_front();
    }
    st.recentEvents.push_back(RecentEvent{st.nextEventSeq++, elapsed, tag, message});
}

inline std::vector<RecentEvent> SnapshotRecentEvents(size_t maxCount = detail::LogState::kMaxRecentEvents) {
    auto& st = detail::GetLogState();
    std::lock_guard<std::mutex> lock(st.mutex);
    const size_t total = st.recentEvents.size();
    const size_t count = (maxCount < total) ? maxCount : total;
    const size_t start = total - count;
    std::vector<RecentEvent> out;
    out.reserve(count);
    for (size_t i = start; i < total; ++i) {
        out.push_back(st.recentEvents[i]);
    }
    return out;
}

inline void ClearRecentEvents() {
    auto& st = detail::GetLogState();
    std::lock_guard<std::mutex> lock(st.mutex);
    st.recentEvents.clear();
}

[[noreturn]] inline void VerifyFailed(const char* expr, const char* message, const char* file, int line) {
    std::fprintf(stderr, "[CHROME_VERIFY FAILED] %s:%d: (%s) -- %s\n", file, line, expr, message);
    std::fflush(stderr);
    {
        auto& st = detail::GetLogState();
        std::lock_guard<std::mutex> lock(st.mutex);
        if (st.file != nullptr) {
            std::fprintf(st.file, "[CHROME_VERIFY FAILED] %s:%d: (%s) -- %s\n", file, line, expr, message);
            std::fflush(st.file);
        }
    }
    std::abort();
}

inline void LogStub(const char* name, const char* file, int line) {
    std::fprintf(stderr, "[CHROME_STUB] %s (%s:%d)\n", name, file, line);
    std::fflush(stderr);
    auto& st = detail::GetLogState();
    std::lock_guard<std::mutex> lock(st.mutex);
    if (st.file != nullptr) {
        std::fprintf(st.file, "[CHROME_STUB] %s (%s:%d)\n", name, file, line);
        std::fflush(st.file);
    }
}

} // namespace chrome::diag

#define CHROME_VERIFY(cond, msg)                                                   \
    do {                                                                           \
        if (!(cond)) {                                                             \
            ::chrome::diag::VerifyFailed(#cond, (msg), __FILE__, __LINE__);        \
        }                                                                          \
    } while (false)

#define CHROME_STUB(name)                                                          \
    do {                                                                           \
        static bool chrome_stub_logged_ = false;                                   \
        if (!chrome_stub_logged_) {                                                \
            chrome_stub_logged_ = true;                                            \
            ::chrome::diag::LogStub((name), __FILE__, __LINE__);                   \
        }                                                                          \
    } while (false)
