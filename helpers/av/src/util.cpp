#include "util.hpp"

#include <algorithm>
#include <condition_variable>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <mutex>
#include <thread>

#include "json.hpp"

int64_t now_us()
{
    return std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

static bool env(const char* name)
{
    const char* v = getenv(name);
    return v && *v && strcmp(v, "0") != 0;
}

bool logging()
{
    static const bool on = env("BLUDCORD_AV_LOG");
    return on;
}

bool testing()
{
    static const bool on = env("BLUDCORD_AV_TEST");
    return on;
}

void say(const char* format, ...)
{
    if (!logging()) return;
    char line[600];
    int64_t t = now_ms();
    int n = snprintf(line, sizeof line, "[%lld.%03lld] ", (long long)(t / 1000 % 100000), (long long)(t % 1000));
    va_list args;
    va_start(args, format);
    n += vsnprintf(line + n, sizeof line - size_t(n) - 1, format, args);
    va_end(args);
    n = std::min(n, int(sizeof line) - 2);
    line[n] = '\n';
    write_stderr(line, size_t(n) + 1);
}

namespace {
std::mutex out_mutex;
std::condition_variable out_signal;
std::deque<std::string> out_lines;
size_t out_size = 0;
bool out_done = false, out_idle = true;
std::thread out_thread;

void out_loop()
{
    name_thread("av-out");
    std::unique_lock lock(out_mutex);
    for (;;) {
        out_idle = out_lines.empty();
        if (out_idle) out_signal.notify_all();
        out_signal.wait(lock, [] { return !out_lines.empty() || out_done; });
        if (out_lines.empty()) return;
        std::string all;
        while (!out_lines.empty() && all.size() < 60000) {
            all += out_lines.front();
            out_lines.pop_front();
        }
        out_size -= all.size();
        out_idle = false;
        lock.unlock();
        // The parent is gone when this fails; stdin tells the main thread the same.
        write_stdout(all.data(), all.size());
        lock.lock();
    }
}
} // namespace

void emit_start() { out_thread = std::thread(out_loop); }

void emit(const std::string& line)
{
    std::lock_guard lock(out_mutex);
    if (out_size > 4 << 20) return;  // a parent that stopped reading must not cost us memory
    out_lines.push_back(line + "\n");
    out_size += line.size() + 1;
    out_signal.notify_all();
}

void emit_finish()
{
    std::unique_lock lock(out_mutex);
    out_done = true;
    out_signal.notify_all();
    out_signal.wait_for(lock, std::chrono::milliseconds(500), [] { return out_idle && out_lines.empty(); });
    if (out_thread.joinable()) out_thread.detach();
}

void trouble(const std::string& text)
{
    say("trouble: %s", text.c_str());
    emit(Obj().s("on", "trouble").s("text", text).done());
}

std::string base64(const uint8_t* d, size_t n)
{
    static const char* abc = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    for (size_t i = 0; i < n; i += 3) {
        uint32_t v = uint32_t(d[i]) << 16 | (i + 1 < n ? uint32_t(d[i + 1]) << 8 : 0) | (i + 2 < n ? d[i + 2] : 0);
        out += abc[v >> 18];
        out += abc[v >> 12 & 63];
        out += i + 1 < n ? abc[v >> 6 & 63] : '=';
        out += i + 2 < n ? abc[v & 63] : '=';
    }
    return out;
}

float slider(double percent)
{
    if (percent <= 0) return 0;
    if (percent <= 100) return float(percent * percent / 10000);
    return float(percent / 100);
}

Wake& main_wake()
{
    static Wake w;
    return w;
}
