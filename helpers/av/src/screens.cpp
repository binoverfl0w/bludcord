// The panel's list of screens and windows, and the small live pictures of each. The list is looked
// at once a second; a picture of each source is renewed every two seconds through Film.
#include "video.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "json.hpp"
#include "util.hpp"

namespace {

bool same_item(const ScreenItem& a, const ScreenItem& b)
{
    return a.id == b.id && a.kind == b.kind && a.name == b.name && a.app == b.app && a.w == b.w && a.h == b.h;
}

bool same_list(const std::vector<ScreenItem>& a, const std::vector<ScreenItem>& b)
{
    return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin(), same_item);
}

class Panel {
  public:
    ~Panel() { stop(); }

    void command(bool on, int box_w, int box_h)
    {
        std::unique_lock lock(m_);
        if (!on) {
            if (running_) {
                stopping_ = true;
                cv_.notify_all();
            }
            lock.unlock();
            join();
            return;
        }
        box_w_ = box_w;
        box_h_ = box_h;
        deadline_ = now_ms() + 5 * 60 * 1000;
        if (running_) {
            for (auto& [id, src] : sources_)
                if (src.film) src.film->size(box_w, box_h);
            next_list_ = 0;
            cv_.notify_all();
            return;
        }
        lock.unlock();
        join();
        lock.lock();
        stopping_ = false;
        running_ = true;
        next_list_ = 0;
        lock.unlock();
        thread_ = std::thread([this] { run(); });
    }

    void stop()
    {
        {
            std::lock_guard lock(m_);
            if (running_) {
                stopping_ = true;
                cv_.notify_all();
            }
        }
        join();
    }

  private:
    // Each source has a worker of its own, so a window that hangs in PrintWindow holds nobody else up.
    struct Worker {
        std::mutex m;
        std::condition_variable cv;
        bool wake = false, stop = false;
        std::thread thread;
    };
    struct Source {
        ScreenItem item;
        std::unique_ptr<Film> film;
        std::shared_ptr<Worker> worker;
        uint64_t token = 0;
        bool busy = false;
        int64_t due = 0;
    };
    struct Done {
        std::string id;
        uint64_t token = 0;
        AVFrame* frame = nullptr;
    };

    void join()
    {
        if (thread_.joinable()) thread_.join();
    }

    void stop_worker(const std::shared_ptr<Worker>& worker)
    {
        if (!worker) return;
        {
            std::lock_guard lock(worker->m);
            worker->stop = true;
            worker->wake = true;
            worker->cv.notify_all();
            if (worker->thread.joinable()) worker->thread.detach();
        }
    }

    void worker_loop(std::shared_ptr<Worker> worker, ScreenItem item, uint64_t token)
    {
        name_thread("av-pick");
        std::unique_lock lock(worker->m);
        while (true) {
            worker->cv.wait(lock, [&] { return worker->stop || worker->wake; });
            if (worker->stop) return;
            worker->wake = false;
            lock.unlock();
            int box_w, box_h;
            {
                std::lock_guard guard(m_);
                box_w = box_w_;
                box_h = box_h_;
            }
            AVFrame* frame = screen_picture(item, box_w, box_h);
            {
                std::lock_guard guard(m_);
                if (!running_) {
                    if (frame) av_frame_free(&frame);
                }
                else {
                    done_.push_back({item.id, token, frame});
                    cv_.notify_all();
                }
            }
            lock.lock();
        }
    }

    void publish(const std::vector<ScreenItem>& items)
    {
        // Called with m_ held.
        int64_t now = now_ms();
        for (auto it = sources_.begin(); it != sources_.end();) {
            bool there = std::any_of(items.begin(), items.end(), [&](const ScreenItem& x) { return x.id == it->first; });
            if (there) {
                ++it;
                continue;
            }
            stop_worker(it->second.worker);
            it = sources_.erase(it);  // its film goes dark with it
        }
        for (auto& item : items) {
            auto found = sources_.find(item.id);
            if (found == sources_.end()) {
                Source src;
                src.item = item;
                src.token = ++tokens_;
                src.film = std::make_unique<Film>("pick:" + item.id, box_w_, box_h_, [this] {
                    poked_ = true;
                    cv_.notify_all();
                });
                // Spread the captures out, so that 24 sources do not all cost their bit at once.
                src.due = now + (phases_++ % 24) * 83;
                auto worker = std::make_shared<Worker>();
                worker->thread = std::thread([this, worker, item, token = src.token] { worker_loop(worker, item, token); });
                src.worker = std::move(worker);
                sources_.emplace(item.id, std::move(src));
            }
            else {
                bool resized = found->second.item.w != item.w || found->second.item.h != item.h;
                found->second.item = item;
                if (resized && !found->second.busy) found->second.due = now;
            }
        }
        bool changed = !told_ || !same_list(shown_, items);
        shown_ = items;
        if (!changed) return;
        told_ = true;
        std::string list;
        for (auto& item : items) {
            if (!list.empty()) list += ",";
            list += Obj().s("id", item.id).s("kind", item.kind).s("name", item.name).s("app", item.app)
                        .i("w", item.w).i("h", item.h).done();
        }
        emit(Obj().s("on", "screens").b("asks", screen_asks()).raw("items", "[" + list + "]").done());
    }

    void drain()
    {
        while (!done_.empty()) {
            Done d = std::move(done_.front());
            done_.pop_front();
            auto it = sources_.find(d.id);
            if (it != sources_.end() && it->second.token == d.token) {
                it->second.busy = false;
                if (d.frame && it->second.film) it->second.film->offer(d.frame, 0);
            }
            if (d.frame) av_frame_free(&d.frame);
        }
    }

    void run()
    {
        name_thread("av-picks");
        std::unique_lock lock(m_);
        while (running_ && !stopping_) {
            int64_t now = now_ms();
            if (now >= deadline_) break;
            if (next_list_ <= now) {
                lock.unlock();
                auto items = screen_items();
                lock.lock();
                next_list_ = now_ms() + 1000;
                if (!running_ || stopping_) break;
                publish(items);
            }
            drain();
            if (poked_.exchange(false)) {
                for (auto& [id, src] : sources_)
                    if (src.film) src.film->flush();
            }
            std::vector<std::shared_ptr<Worker>> jobs;
            int64_t now2 = now_ms();
            int64_t wake_at = std::min(next_list_, deadline_);
            for (auto& [id, src] : sources_) {
                if (src.busy) continue;
                if (now2 >= src.due) {
                    src.busy = true;
                    src.due = now2 + 2000;
                    if (src.worker) jobs.push_back(src.worker);
                }
                else {
                    wake_at = std::min(wake_at, src.due);
                }
            }
            if (!jobs.empty()) {
                lock.unlock();
                for (auto& worker : jobs) {
                    std::lock_guard wake_lock(worker->m);
                    worker->wake = true;
                    worker->cv.notify_one();
                }
                lock.lock();
                continue;
            }
            int64_t wait_ms = std::max<int64_t>(0, wake_at - now_ms());
            cv_.wait_for(lock, std::chrono::milliseconds(wait_ms));
        }
        for (auto& [id, src] : sources_) stop_worker(src.worker);
        sources_.clear();
        shown_.clear();
        told_ = false;
        while (!done_.empty()) {
            if (done_.front().frame) av_frame_free(&done_.front().frame);
            done_.pop_front();
        }
        running_ = false;
        stopping_ = false;
    }

    std::mutex m_;
    std::condition_variable cv_;
    std::thread thread_;
    bool running_ = false, stopping_ = false, told_ = false;
    int box_w_ = 320, box_h_ = 180;
    int64_t deadline_ = 0, next_list_ = 0;
    std::vector<ScreenItem> shown_;
    std::map<std::string, Source> sources_;
    std::deque<Done> done_;
    std::atomic<bool> poked_{false};
    uint64_t tokens_ = 0;
    uint64_t phases_ = 0;
};

Panel& panel()
{
    static Panel p;
    return p;
}

} // namespace

void screens_command(const Json& c)
{
    bool on = c.flag("on");
    int w = c.integer("w", 320, 0, 4096), h = c.integer("h", 180, 0, 4096);
    if (w <= 0) w = 320;
    if (h <= 0) h = 180;
    panel().command(on, std::max(16, w), std::max(16, h));
}

void screens_stop()
{
    panel().stop();
}
