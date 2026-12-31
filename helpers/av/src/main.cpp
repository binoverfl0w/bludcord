#include <csignal>
#include <cstdlib>
#include <cstring>
#include <string>

#include <dirent.h>
#include <fcntl.h>
#include <malloc.h>
#include <poll.h>
#include <sodium.h>
#include <sys/prctl.h>
#include <unistd.h>

extern "C" {
#include <libavutil/log.h>
}

#include "call.hpp"
#include "dave.hpp"
#include "film.hpp"
#include "json.hpp"
#include "play.hpp"
#include "sandbox.hpp"
#include "sound.hpp"
#include "video.hpp"
#include "web.hpp"

static volatile sig_atomic_t over = 0;
static pid_t parent;

static void on_signal(int s)
{
    // The parent-died signal also comes when only the thread that started us ended.
    if (s == SIGHUP && getppid() == parent) return;
    over = 1;
    alarm(4);
    main_wake().ring();
}

static void devices()
{
    std::vector<pulse::Device> in, out;
    if (!pulse::devices(in, out)) trouble("There is no sound server (PipeWire or PulseAudio).");
    auto list = [](auto& all) {
        std::string s;
        for (auto& d : all) s += (s.empty() ? "" : ",") + Obj().s("id", d.id).s("name", d.name).done();
        return "[" + s + "]";
    };
    auto cams = cameras();
    emit(Obj().s("on", "devices").raw("inputs", list(in)).raw("outputs", list(out)).raw("cameras", list(cams)).done());
    main_wake().ring();
}

static void command(const Json& c)
{
    std::string what = c.str("do"), id = c.str("id");
    bool on = c.flag("on");
    if (what == "seen") Film::seen(c.str("key"));
    else if (what == "call") calls::join(c);
    else if (what == "hang") calls::hang(id);
    else if (what == "mute") sound::set_mute(on);
    else if (what == "deaf") sound::set_deaf(on);
    else if (what == "volume") sound::set_volume(c.str("user"), c.num("to", 100));
    else if (what == "input") {
        sound::Input i;
        i.device = c.str("device");
        i.gain = std::clamp(c.num("gain", 100), 0.0, 100.0);
        i.gate = std::clamp(c.num("gate", 0), 0.0, 100.0);
        auto noise = c.str("noise", "strong");
        i.noise = noise == "off" ? sound::Noise::Off : noise == "gentle" ? sound::Noise::Gentle : sound::Noise::Strong;
        i.open = c.flag("open");
        i.echo = c.flag("echo", true);
        i.hold = c.flag("hold");
        sound::set_input(i);
    }
    else if (what == "output") sound::set_output(c.str("device"), std::clamp(c.num("gain", 100), 0.0, 100.0));
    else if (what == "talk") sound::set_talk(on);
    else if (what == "devices") devices();
    else if (what == "camera") calls::share(c, false);
    else if (what == "screen") calls::share(c, true);
    else if (what == "look") calls::look(c);
    else if (what == "play") players::play(c);
    else if (what == "hold") players::hold(id, on);
    else if (what == "seek") players::seek(id, c.num("to"));
    else if (what == "loud") players::loud(id, c.num("to", 100));
    else if (what == "stop") players::stop(id);
    else if (what == "try") sound::try_mic(c.str("what"));
    else if (what == "record") sound::record(c.str("path"));
    else if (what == "recorded") sound::recorded(c.flag("keep"));
    else if (what == "sound") players::sound(c.str("url"), c.num("gain", 100));
    else if (what == "chime") sound::chime(c.str("what"));
}

// Picture files of a helper that was killed before it could tidy up.
static void tidy()
{
    const char* dir = getenv("XDG_RUNTIME_DIR");
    DIR* d = opendir(dir && *dir ? dir : "/tmp");
    if (!d) return;
    while (auto e = readdir(d)) {
        int pid, n;
        if (sscanf(e->d_name, "bludcord-av-%d-%d.film", &pid, &n) == 2 && kill(pid, 0) < 0 && errno == ESRCH)
            unlinkat(dirfd(d), e->d_name, 0);
    }
    closedir(d);
}

int main()
{
    parent = getppid();
    main_wake();
    struct sigaction a{};
    a.sa_handler = on_signal;
    for (int s : {SIGHUP, SIGTERM, SIGINT}) sigaction(s, &a, nullptr);
    signal(SIGPIPE, SIG_IGN);
    prctl(PR_SET_PDEATHSIG, SIGHUP);
    if (getppid() != parent) return 0;
    if (!logging()) {
        // Libraries print to stderr as they please.
        int null = open("/dev/null", O_WRONLY | O_CLOEXEC);
        if (null >= 0) dup2(null, 2);
    }
    // One arena for each of our many short threads would add up.
    mallopt(M_ARENA_MAX, 4);
    tidy();
    if (sodium_init() < 0) return 1;
    web::start();
    Dave::quiet_log();
    av_log_set_level(logging() ? AV_LOG_ERROR : AV_LOG_QUIET);
    sandbox();
    emit_start();
    emit(Obj().s("on", "hello").i("version", 1).done());

    fcntl(0, F_SETFL, fcntl(0, F_GETFL) | O_NONBLOCK);
    std::string rest;
    bool busy = false, skipping = false;
    while (!over) {
        pollfd p[2] = {{0, POLLIN, 0}, {main_wake().fd(), POLLIN, 0}};
        int n = poll(p, 2, busy ? 1000 : -1);
        if (over) break;
        if (n > 0 && p[1].revents) {
            main_wake().clear();
            busy = true;
        }
        if (n > 0 && p[0].revents) {
            char b[65536];
            ssize_t got = read(0, b, sizeof b);
            if (got == 0 || (got < 0 && errno != EAGAIN && errno != EINTR)) break;
            if (got > 0) rest.append(b, size_t(got));
            size_t from = 0;
            for (size_t end; (end = rest.find('\n', from)) != std::string::npos; from = end + 1) {
                if (std::exchange(skipping, false)) continue;
                Json c;
                if (Json::parse(std::string_view(rest).substr(from, end - from), c)) command(c);
            }
            rest.erase(0, from);
            if (rest.size() > 1 << 20) {
                rest.clear();
                skipping = true;
            }
            busy = true;
        }
        sound::tend_try();
        if (busy && !sound::tick()) {
            busy = false;
            malloc_trim(0);
        }
    }
    alarm(4);
    players::stop_all();
    calls::leave_all();
    sound::stop();
    Film::sweep();
    emit_finish();
    _exit(0);
}
