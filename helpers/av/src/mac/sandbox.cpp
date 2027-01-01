#include "../sandbox.hpp"

#include <climits>
#include <cstdint>
#include <cstdlib>
#include <string>

#include <mach-o/dyld.h>
#include <pwd.h>
#include <sandbox.h>
#include <sys/types.h>
#include <sys/ptrace.h>
#include <sys/resource.h>
#include <unistd.h>

#include "../util.hpp"

namespace {
// The rules are about real paths, and /tmp and /var are links. Empty when there is no such place.
std::string real(const std::string& path)
{
    char out[PATH_MAX];
    return !path.empty() && realpath(path.c_str(), out) ? out : "";
}

// ` (subpath "...")`, or nothing for a place that is not there or would be the whole disk.
std::string below(const std::string& path)
{
    if (path.empty() || path == "/") return {};
    std::string out = " (subpath \"";
    for (char c : path) {
        if (c == '"' || c == '\\') out += '\\';
        out += c;
    }
    return out + "\")";
}

// The app this is in, or else the folder.
std::string own_place()
{
    char raw[PATH_MAX];
    uint32_t room = sizeof raw;
    if (_NSGetExecutablePath(raw, &room) != 0) return {};
    std::string path = real(raw);
    size_t app = path.rfind(".app/Contents/");
    return path.substr(0, app != std::string::npos ? app + 4 : path.rfind('/'));
}
} // namespace

// The system's services (sound, cameras, the screen, video decoders) are left as they are: they run in
// programs of their own, and the user is asked for the microphone, the camera and the screen by macOS.
// Taken away are the user's files, writing nearly anywhere, and starting other programs.
void sandbox()
{
    if (!testing()) {
        // Memory of a process in a call is nobody else's business (and holds its keys).
        ptrace(PT_DENY_ATTACH, 0, nullptr, 0);
        rlimit none{0, 0};
        setrlimit(RLIMIT_CORE, &none);
    }

    auto env = [](const char* name) { return std::string(getenv(name) ? getenv(name) : ""); };
    char own_temp[PATH_MAX];
    size_t n = confstr(_CS_DARWIN_USER_TEMP_DIR, own_temp, sizeof own_temp);
    const passwd* user = getpwuid(getuid());
    std::string home = real(user && user->pw_dir ? user->pw_dir : ""), said_home = real(env("HOME"));

    // Pictures, and recordings of the microphone, go here.
    std::string scratch = below(real(runtime_dir())) + below(real(env("TMPDIR"))) + below(real("/tmp"));
    if (n > 1 && n <= sizeof own_temp) scratch += below(real(own_temp));

    std::string readable = scratch + below(own_place());
    if (!home.empty()) readable += below(home + "/Library/Audio") + below(home + "/Library/ColorSync");

    // Of the rules that fit, the last one counts.
    std::string rules = "(version 1)\n(allow default)\n"
        "(deny process-exec* process-fork lsopen appleevent-send job-creation)\n"
        "(deny file-write*)\n"
        "(allow file-write-data (subpath \"/dev\"))\n"
        "(allow file-write*" + scratch + ")\n"
        "(deny file-read-data (subpath \"/Users\") (subpath \"/Volumes\")" + below(home) + below(said_home) + ")\n"
        "(allow file-read-data" + readable + ")\n";

    char* why = nullptr;
    // Deprecated for years in favour of the App Sandbox, which a program started by another cannot choose
    // for itself. Flags of 0 mean that the rules themselves are given, as browsers do it.
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
    if (sandbox_init(rules.c_str(), 0, &why) != 0) {
        say("sandbox: not in force: %s", why ? why : "");
        if (why) sandbox_free_error(why);
        exit_now(1);
    }
#pragma clang diagnostic pop
}
