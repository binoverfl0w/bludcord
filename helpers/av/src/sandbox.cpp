#include "sandbox.hpp"

#include <cstdlib>
#include <string>

#include <fcntl.h>
#include <linux/landlock.h>
#include <sys/prctl.h>
#include <sys/syscall.h>
#include <unistd.h>

#include "util.hpp"

void sandbox()
{
    prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0);
    // Memory of a process in a call is nobody else's business (and holds its keys).
    prctl(PR_SET_DUMPABLE, testing() && !getenv("BLUDCORD_AV_TEST_PORTAL") ? 1 : 0, 0, 0, 0);

    long version = syscall(SYS_landlock_create_ruleset, nullptr, 0, LANDLOCK_CREATE_RULESET_VERSION);
    if (version < 1) return;
    uint64_t read = LANDLOCK_ACCESS_FS_READ_FILE | LANDLOCK_ACCESS_FS_READ_DIR;
    uint64_t write = LANDLOCK_ACCESS_FS_WRITE_FILE | LANDLOCK_ACCESS_FS_REMOVE_FILE | LANDLOCK_ACCESS_FS_REMOVE_DIR
        | LANDLOCK_ACCESS_FS_MAKE_CHAR | LANDLOCK_ACCESS_FS_MAKE_DIR | LANDLOCK_ACCESS_FS_MAKE_REG | LANDLOCK_ACCESS_FS_MAKE_SOCK
        | LANDLOCK_ACCESS_FS_MAKE_FIFO | LANDLOCK_ACCESS_FS_MAKE_BLOCK | LANDLOCK_ACCESS_FS_MAKE_SYM;
    if (version >= 3) write |= LANDLOCK_ACCESS_FS_TRUNCATE;
    landlock_ruleset_attr rules{};
    rules.handled_access_fs = read | write | LANDLOCK_ACCESS_FS_EXECUTE;
    int fd = int(syscall(SYS_landlock_create_ruleset, &rules, sizeof rules, 0));
    if (fd < 0) return;
    auto allow = [&](const std::string& path, uint64_t what) {
        int at = open(path.c_str(), O_PATH | O_CLOEXEC);
        if (at < 0) return;
        landlock_path_beneath_attr r{};
        r.allowed_access = what;
        r.parent_fd = at;
        syscall(SYS_landlock_add_rule, fd, LANDLOCK_RULE_PATH_BENEATH, &r, 0);
        close(at);
    };
    for (auto p : {"/usr", "/etc", "/proc", "/sys", "/run", "/lib", "/lib64", "/opt", "/nix", "/gnu", "/var/lib"}) allow(p, read);
    allow("/dev", read | LANDLOCK_ACCESS_FS_WRITE_FILE | (version >= 3 ? LANDLOCK_ACCESS_FS_TRUNCATE : 0));
    auto env = [](const char* name) { return std::string(getenv(name) ? getenv(name) : ""); };
    std::string home = env("HOME"), run = env("XDG_RUNTIME_DIR"), cache = env("XDG_CACHE_HOME");
    // Pictures, and recordings of the microphone, go here.
    for (auto& p : {std::string("/tmp"), std::string("/dev/shm"), run, (cache.empty() ? home + "/.cache" : cache) + "/bludcord"})
        if (!p.empty()) allow(p, read | write);
    for (auto p : {"/.config/pulse", "/.pulse", "/.config/pipewire", "/.config/openssl"}) allow(home + p, read);
    if (syscall(SYS_landlock_restrict_self, fd, 0) < 0) say("sandbox: not in force");
    close(fd);
}
