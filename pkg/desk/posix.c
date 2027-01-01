// Linux and macOS: programs that are spoken to, pictures shared with them, and where this one is.
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "desk.h"
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <spawn.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#ifdef __APPLE__
#include <mach-o/dyld.h>
#endif

extern char **environ;

uint64_t desk_shortcuts_set(const uint64_t *chords, uint64_t count) { (void)chords; (void)count; return 0; }
uint64_t desk_shortcut_take(void) { return 0; }
uint64_t desk_backslash_bindable(void) { return 0; }

uint64_t desk_huge(uint64_t on);

// ---- programs ----

/// `in` is written to it and `out` read from it.
static struct { pthread_mutex_t mu; bool used; int in, out; pid_t pid; bool group; } kids[DESK_CHILDREN] = {
    [0 ... DESK_CHILDREN - 1] = { .mu = PTHREAD_MUTEX_INITIALIZER, .in = -1, .out = -1 },
};
static pthread_mutex_t kids_mu = PTHREAD_MUTEX_INITIALIZER;

/// Out of the way of the numbers that the program is to have them under, and not for anyone else's children.
static int aside(int fd) {
    int far = fcntl(fd, F_DUPFD_CLOEXEC, 10);
    close(fd);
    return far;
}

static bool two_ways(int in[2], int out[2]) {
    // The way to it is a socket, so that a dead program is an answer and no signal.
#ifdef __APPLE__
    if (socketpair(AF_UNIX, SOCK_STREAM, 0, in) != 0) return false;
    setsockopt(in[0], SOL_SOCKET, SO_NOSIGPIPE, &(int){ 1 }, sizeof(int));
    const bool good = pipe(out) == 0;
#else
    if (socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, in) != 0) return false;
    const bool good = pipe2(out, O_CLOEXEC) == 0;
#endif
    if (!good) { close(in[0]); close(in[1]); return false; }
    for (int i = 0; i < 2; i++) { in[i] = aside(in[i]); out[i] = aside(out[i]); }
    if (in[0] >= 0 && in[1] >= 0 && out[0] >= 0 && out[1] >= 0) return true;
    for (int i = 0; i < 2; i++) { if (in[i] >= 0) close(in[i]); if (out[i] >= 0) close(out[i]); }
    return false;
}

/// Starts a program: its name and what it is told, each ended by a 0. Answers which one it is, counted
/// from 1, or 0 when there is none by that name.
uint64_t desk_child_start(const uint8_t *words, uint64_t len, uint64_t at) {
    char *said[64] = {0};
    char *copy = malloc(len + 1);
    int   n = 0;
    if (!copy) return 0;
    memcpy(copy, words, len);
    copy[len] = 0;
    for (uint64_t i = 0; i < len && n < 63; i += strlen(copy + i) + 1) said[n++] = copy + i;

    uint64_t slot = 0;
    pthread_mutex_lock(&kids_mu);
    while (slot < DESK_CHILDREN && kids[slot].used) slot++;
    if (slot < DESK_CHILDREN) kids[slot].used = true;
    pthread_mutex_unlock(&kids_mu);
    int in[2], out[2];
    if (n == 0 || slot == DESK_CHILDREN || !two_ways(in, out)) {
        if (slot < DESK_CHILDREN) kids[slot].used = false;
        free(copy);
        return 0;
    }

    posix_spawn_file_actions_t acts;
    posix_spawnattr_t          how;
    posix_spawn_file_actions_init(&acts);
    posix_spawnattr_init(&how);
    const int first = at == DESK_AT_PIPES ? 3 : 0;
    char     *nothing[] = { NULL };
    short     flags = 0;
    if (at == DESK_AT_PIPES) {
        posix_spawn_file_actions_addopen(&acts, 0, "/dev/null", O_RDONLY, 0);
        posix_spawn_file_actions_addopen(&acts, 1, "/dev/null", O_WRONLY, 0);
        posix_spawn_file_actions_addopen(&acts, 2, "/dev/null", O_WRONLY, 0);
        // It has programs of its own, which go when it does.
        flags |= POSIX_SPAWN_SETPGROUP;
        posix_spawnattr_setpgroup(&how, 0);
    }
#ifdef __APPLE__
    flags |= POSIX_SPAWN_CLOEXEC_DEFAULT;
    if (at != DESK_AT_PIPES) posix_spawn_file_actions_addinherit_np(&acts, 2);
#endif
    posix_spawn_file_actions_adddup2(&acts, in[1], first);
    posix_spawn_file_actions_adddup2(&acts, out[1], first + 1);
    posix_spawnattr_setflags(&how, flags);
    pid_t pid = 0;
    if (at == DESK_AT_PIPES) desk_huge(1);
    const int bad = posix_spawnp(&pid, said[0], &acts, &how, said, at == DESK_ALONE ? nothing : environ);
    if (at == DESK_AT_PIPES) desk_huge(0);
    posix_spawn_file_actions_destroy(&acts);
    posix_spawnattr_destroy(&how);
    free(copy);
    close(in[1]);
    close(out[1]);
    if (bad) {
        close(in[0]);
        close(out[0]);
        kids[slot].used = false;
        return 0;
    }
    pthread_mutex_lock(&kids[slot].mu);
    kids[slot].in = in[0];
    kids[slot].out = out[0];
    kids[slot].pid = pid;
    kids[slot].group = at == DESK_AT_PIPES;
    pthread_mutex_unlock(&kids[slot].mu);
    return slot + 1;
}

/// Says something to it. 0 when it does not listen any more.
uint64_t desk_child_say(uint64_t id, const uint8_t *text, uint64_t len) {
    if (id == 0 || id > DESK_CHILDREN) return 0;
    pthread_mutex_lock(&kids[id - 1].mu);
    bool good = kids[id - 1].in >= 0;
    for (uint64_t at = 0; good && at < len;) {
#ifdef __APPLE__
        ssize_t n = send(kids[id - 1].in, text + at, len - at, 0);
#else
        ssize_t n = send(kids[id - 1].in, text + at, len - at, MSG_NOSIGNAL);
#endif
        if (n > 0) at += (uint64_t)n;
        else if (errno != EINTR) good = false;
    }
    pthread_mutex_unlock(&kids[id - 1].mu);
    return good;
}

/// Nothing more will be said, which most take as the word to end.
uint64_t desk_child_hush(uint64_t id) {
    if (id == 0 || id > DESK_CHILDREN) return 0;
    pthread_mutex_lock(&kids[id - 1].mu);
    if (kids[id - 1].in >= 0) close(kids[id - 1].in);
    kids[id - 1].in = -1;
    pthread_mutex_unlock(&kids[id - 1].mu);
    return 1;
}

/// Waits up to `ms` for what it says. 0 when it has said all, `DESK_QUIET` when the time is up.
uint64_t desk_child_hear(uint64_t id, uint8_t *out, uint64_t cap, uint64_t ms) {
    if (id == 0 || id > DESK_CHILDREN) return 0;
    const int fd = kids[id - 1].out;
    for (;;) {
        if (ms != DESK_QUIET) {
            const int r = poll(&(struct pollfd){ .fd = fd, .events = POLLIN }, 1, (int)ms);
            if (r == 0 || (r < 0 && errno == EINTR)) return DESK_QUIET;
        }
        const ssize_t n = read(fd, out, cap);
        if (n > 0) return (uint64_t)n;
        if (n < 0 && errno == EINTR) continue;
        return 0;
    }
}

/// Gives it up to `ms` to end by itself, then makes it. 1 when it ended well.
uint64_t desk_child_end(uint64_t id, uint64_t ms) {
    if (id == 0 || id > DESK_CHILDREN) return 0;
    desk_child_hush(id);
    const pid_t pid = kids[id - 1].pid;
    int         end = 1;
    pid_t       got = 0;
    for (uint64_t gone = 0;; gone += 5) {
        got = waitpid(pid, &end, WNOHANG);
        if (got == pid || (got < 0 && errno != EINTR) || gone >= ms) break;
        nanosleep(&(struct timespec){ .tv_nsec = 5000000 }, NULL);
    }
    const bool well = got == pid && WIFEXITED(end) && WEXITSTATUS(end) == 0;
    if (kids[id - 1].group) kill(-pid, SIGKILL);
    if (got != pid) {
        kill(pid, SIGKILL);
        while (waitpid(pid, &end, 0) < 0 && errno == EINTR) {}
    }
    close(kids[id - 1].out);
    pthread_mutex_lock(&kids_mu);
    kids[id - 1].out = -1;
    kids[id - 1].used = false;
    pthread_mutex_unlock(&kids_mu);
    return well;
}

// ---- moving pictures ----

// A file of each that both programs have mapped. `helpers/av/PROTOCOL.md` has the layout.
#define FILMS 32
static struct { const uint8_t *at; size_t size; } film[FILMS];

uint64_t desk_film_close(uint64_t slot) {
    if (slot < FILMS && film[slot].at) { munmap((void *)film[slot].at, film[slot].size); film[slot].at = NULL; }
    return 0;
}

uint64_t desk_film_open(uint64_t slot, const uint8_t *name, uint64_t len) {
    char path[4096];
    if (slot >= FILMS || len == 0 || len >= sizeof path) return 0;
    memcpy(path, name, len);
    path[len] = 0;
    desk_film_close(slot);
    int fd = open(path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
    if (fd < 0) return 0;
    struct stat st;
    void       *at = fstat(fd, &st) == 0 && st.st_size >= 64 ? mmap(NULL, (size_t)st.st_size, PROT_READ, MAP_SHARED, fd, 0) : MAP_FAILED;
    close(fd);
    if (at == MAP_FAILED) return 0;
    film[slot].at = at;
    film[slot].size = (size_t)st.st_size;
    return 1;
}

/// The newest picture: its size as `w << 32 | h`, or 0. With room for it in `out`, also what is on it.
uint64_t desk_film_frame(uint64_t slot, uint8_t *out, uint64_t cap) {
    if (slot >= FILMS || !film[slot].at) return 0;
    return desk_film_picture(film[slot].at, (uint64_t)film[slot].size, out, cap);
}

// ---- the notification area ----
// Nothing of the kind on Linux and macOS: the calls answer "not here".
uint64_t desk_tray_start(const uint8_t *tip, uint64_t tip_len, const uint8_t *menu, uint64_t menu_len) {
    (void)tip; (void)tip_len; (void)menu; (void)menu_len;
    return 0;
}
uint64_t desk_tray_set(const uint8_t *tip, uint64_t tip_len, const uint8_t *menu, uint64_t menu_len) {
    (void)tip; (void)tip_len; (void)menu; (void)menu_len;
    return 0;
}
uint64_t desk_tray_take(void) { return 0; }
uint64_t desk_tray_stop(void) { return 0; }
uint64_t desk_one_start(void) { return 0; }

// ---- where this program is ----

uint64_t desk_program(uint8_t *out, uint64_t cap) {
    char path[4096];
#ifdef __APPLE__
    char     raw[4096];
    uint32_t room = sizeof raw;
    if (_NSGetExecutablePath(raw, &room) != 0 || !realpath(raw, path)) return 0;
    const size_t n = strlen(path);
#else
    const ssize_t got = readlink("/proc/self/exe", path, sizeof path);
    if (got <= 0) return 0;
    const size_t n = (size_t)got;
#endif
    if (n > cap) return 0;
    memcpy(out, path, n);
    return n;
}
