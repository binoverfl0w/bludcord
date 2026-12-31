// A made-up camera for tests.
#include "video.hpp"

#include <atomic>
#include <thread>

namespace {

// Left half red, right half blue, and a white square that runs across.
class Pattern : public Camera {
  public:
    Pattern(int w, int h, int fps, Got got)
    {
        thread_ = std::thread([=, this] {
            name_thread("av-pattern");
            int64_t next = now_us();
            for (int count = 0; !stop_; ++count) {
                auto f = av_frame_alloc();
                f->format = AV_PIX_FMT_BGR0;
                f->width = w;
                f->height = h;
                if (av_frame_get_buffer(f, 0) == 0) {
                    int side = h / 8, x0 = count * 8 % (w - side), y0 = h / 2 - side / 2;
                    for (int y = 0; y < h; ++y) {
                        auto row = reinterpret_cast<uint32_t*>(f->data[0] + y * f->linesize[0]);
                        for (int x = 0; x < w; ++x)
                            row[x] = x >= x0 && x < x0 + side && y >= y0 && y < y0 + side ? 0xFFFFFF : x < w / 2 ? 0xE00000 : 0x0000E0;
                    }
                    got(f);
                }
                av_frame_free(&f);
                next += 1000000 / fps;
                int64_t wait = next - now_us();
                if (wait > 0) sleep_us(wait);
            }
        });
    }
    ~Pattern() override
    {
        stop_ = true;
        thread_.join();
    }

  private:
    std::atomic<bool> stop_{false};
    std::thread thread_;
};

} // namespace

std::unique_ptr<Camera> open_pattern(int w, int h, int fps, Camera::Got got, Camera::Gone)
{
    return std::make_unique<Pattern>(w, h, fps, std::move(got));
}
