// Cameras, by Video4Linux, and a made-up one for tests.
#include "video.hpp"

#include <algorithm>
#include <cerrno>
#include <cstring>

extern "C" {
#include <libavcodec/avcodec.h>
}
#include <dirent.h>
#include <fcntl.h>
#include <linux/videodev2.h>
#include <poll.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>

namespace {

int ask(int fd, unsigned long what, void* with)
{
    int r;
    do r = ioctl(fd, what, with);
    while (r < 0 && errno == EINTR);
    return r;
}

bool takes_pictures(int fd, v4l2_capability& cap)
{
    if (ask(fd, VIDIOC_QUERYCAP, &cap) < 0) return false;
    uint32_t c = cap.capabilities & V4L2_CAP_DEVICE_CAPS ? cap.device_caps : cap.capabilities;
    return (c & V4L2_CAP_VIDEO_CAPTURE) && (c & V4L2_CAP_STREAMING);
}

class V4l : public Camera {
  public:
    ~V4l() override
    {
        stop_ = true;
        wake_.ring();
        if (thread_.joinable()) thread_.join();
        if (fd_ >= 0) {
            int type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
            ask(fd_, VIDIOC_STREAMOFF, &type);
            for (auto& [p, n] : maps_) munmap(p, n);
            close(fd_);
        }
        close_codec(jpeg_);
    }

    bool open(const std::string& device, int w, int h, int fps, std::string& why)
    {
        fd_ = ::open(device.c_str(), O_RDWR | O_NONBLOCK | O_CLOEXEC);
        v4l2_capability cap{};
        if (fd_ < 0 || !takes_pictures(fd_, cap)) {
            why = "The camera could not be opened.";
            return false;
        }
        uint32_t has = 0;
        bool mjpeg = false, yuyv = false, nv12 = false;
        for (;; ++has) {
            v4l2_fmtdesc d{};
            d.index = has;
            d.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
            if (has > 64 || ask(fd_, VIDIOC_ENUM_FMT, &d) < 0) break;
            mjpeg |= d.pixelformat == V4L2_PIX_FMT_MJPEG;
            yuyv |= d.pixelformat == V4L2_PIX_FMT_YUYV;
            nv12 |= d.pixelformat == V4L2_PIX_FMT_NV12;
        }
        // Over USB only JPEG is quick enough for large pictures.
        bool large = w * h > 640 * 480;
        uint32_t pick = mjpeg && (large || !(yuyv || nv12)) ? V4L2_PIX_FMT_MJPEG : nv12 ? V4L2_PIX_FMT_NV12 : V4L2_PIX_FMT_YUYV;
        v4l2_format f{};
        f.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
        f.fmt.pix.width = uint32_t(w);
        f.fmt.pix.height = uint32_t(h);
        f.fmt.pix.pixelformat = pick;
        f.fmt.pix.field = V4L2_FIELD_ANY;
        if (ask(fd_, VIDIOC_S_FMT, &f) < 0) {
            why = errno == EBUSY ? "Another program is using the camera." : "The camera refused the picture size.";
            return false;
        }
        w_ = int(f.fmt.pix.width);
        h_ = int(f.fmt.pix.height);
        stride_ = int(f.fmt.pix.bytesperline);
        kind_ = f.fmt.pix.pixelformat;
        full_ = f.fmt.pix.quantization == V4L2_QUANTIZATION_FULL_RANGE;
        if (w_ < 16 || h_ < 16 || w_ > 8192 || h_ > 8192
            || (kind_ != V4L2_PIX_FMT_MJPEG && kind_ != V4L2_PIX_FMT_NV12 && kind_ != V4L2_PIX_FMT_YUYV)) {
            why = "The camera has no kind of picture we understand.";
            return false;
        }
        if (kind_ == V4L2_PIX_FMT_MJPEG && !(jpeg_ = open_decoder(AV_CODEC_ID_MJPEG, nullptr, true))) {
            why = "The camera's pictures cannot be decoded.";
            return false;
        }
        v4l2_streamparm parm{};
        parm.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
        parm.parm.capture.timeperframe = {1, uint32_t(fps)};
        ask(fd_, VIDIOC_S_PARM, &parm);
        v4l2_requestbuffers req{};
        req.count = 4;
        req.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
        req.memory = V4L2_MEMORY_MMAP;
        if (ask(fd_, VIDIOC_REQBUFS, &req) < 0 || req.count < 2) {
            why = "Another program is using the camera.";
            return false;
        }
        for (uint32_t i = 0; i < req.count; ++i) {
            v4l2_buffer b{};
            b.index = i;
            b.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
            b.memory = V4L2_MEMORY_MMAP;
            if (ask(fd_, VIDIOC_QUERYBUF, &b) < 0) break;
            void* p = mmap(nullptr, b.length, PROT_READ | PROT_WRITE, MAP_SHARED, fd_, b.m.offset);
            if (p == MAP_FAILED) break;
            maps_.push_back({p, b.length});
            ask(fd_, VIDIOC_QBUF, &b);
        }
        int type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
        if (maps_.size() < 2 || ask(fd_, VIDIOC_STREAMON, &type) < 0) {
            why = "The camera did not start.";
            return false;
        }
        say("camera: %dx%d %.4s", w_, h_, reinterpret_cast<char*>(&kind_));
        thread_ = std::thread([this] { run(); });
        return true;
    }

    Got got_;
    Gone gone_;

  private:
    void run()
    {
        name_thread("av-camera");
        auto pic = av_frame_alloc();
        auto pkt = av_packet_alloc();
        while (!stop_) {
            pollfd p[2] = {{fd_, POLLIN, 0}, {wake_.fd(), POLLIN, 0}};
            int n = poll(p, 2, 5000);
            if (stop_) break;
            v4l2_buffer b{};
            b.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
            b.memory = V4L2_MEMORY_MMAP;
            if (n == 0 || (n > 0 && ask(fd_, VIDIOC_DQBUF, &b) < 0 && errno != EAGAIN)) {
                gone_("The camera stopped.");
                break;
            }
            if (n < 0 || !(b.flags & V4L2_BUF_FLAG_MAPPED) || b.index >= maps_.size()) continue;
            auto [data, room] = maps_[b.index];
            size_t size = std::min<size_t>(b.bytesused, room);
            if (!(b.flags & V4L2_BUF_FLAG_ERROR)) picture(static_cast<uint8_t*>(data), size, pic, pkt);
            ask(fd_, VIDIOC_QBUF, &b);
        }
        av_frame_free(&pic);
        av_packet_free(&pkt);
    }

    void picture(const uint8_t* d, size_t n, AVFrame* pic, AVPacket* pkt)
    {
        if (jpeg_) {
            if (n < 4 || av_new_packet(pkt, int(n)) < 0) return;
            memcpy(pkt->data, d, n);
            if (avcodec_send_packet(jpeg_, pkt) == 0)
                while (avcodec_receive_frame(jpeg_, pic) == 0) {
                    pic->color_range = AVCOL_RANGE_JPEG;
                    got_(pic);
                    av_frame_unref(pic);
                }
            av_packet_unref(pkt);
            return;
        }
        bool nv12 = kind_ == V4L2_PIX_FMT_NV12;
        int row = nv12 ? w_ : 2 * w_, rows = nv12 ? h_ + h_ / 2 : h_, stride = std::max(stride_, row);
        if (n < size_t(stride) * size_t(rows - 1) + size_t(row)) return;
        pic->format = nv12 ? AV_PIX_FMT_NV12 : AV_PIX_FMT_YUYV422;
        pic->width = w_;
        pic->height = h_;
        pic->color_range = full_ ? AVCOL_RANGE_JPEG : AVCOL_RANGE_MPEG;
        if (av_frame_get_buffer(pic, 0) == 0) {
            for (int y = 0; y < h_; ++y) memcpy(pic->data[0] + y * pic->linesize[0], d + y * stride, size_t(row));
            if (nv12)
                for (int y = 0; y < h_ / 2; ++y) memcpy(pic->data[1] + y * pic->linesize[1], d + (h_ + y) * stride, size_t(row));
            got_(pic);
        }
        av_frame_unref(pic);
    }

    int fd_ = -1, w_ = 0, h_ = 0, stride_ = 0;
    uint32_t kind_ = 0;
    bool full_ = false;
    AVCodecContext* jpeg_ = nullptr;
    std::vector<std::pair<void*, size_t>> maps_;
    std::atomic<bool> stop_{false};
    Wake wake_;
    std::thread thread_;
};

} // namespace

std::vector<CameraName> cameras()
{
    std::vector<CameraName> out;
    std::vector<int> numbers;
    if (DIR* d = opendir("/dev")) {
        while (auto e = readdir(d))
            if (!strncmp(e->d_name, "video", 5) && e->d_name[5] >= '0' && e->d_name[5] <= '9') numbers.push_back(atoi(e->d_name + 5));
        closedir(d);
    }
    std::sort(numbers.begin(), numbers.end());
    for (int n : numbers) {
        std::string path = "/dev/video" + std::to_string(n);
        int fd = open(path.c_str(), O_RDWR | O_NONBLOCK | O_CLOEXEC);
        if (fd < 0) continue;
        v4l2_capability cap{};
        if (takes_pictures(fd, cap)) {
            cap.card[sizeof cap.card - 1] = 0;
            out.push_back({path, reinterpret_cast<char*>(cap.card)});
        }
        close(fd);
    }
    return out;
}

std::unique_ptr<Camera> open_camera(const std::string& device, int w, int h, int fps, Camera::Got got, Camera::Gone gone, std::string& why)
{
    if (testing() && device.empty()) return open_pattern(w, h, fps, std::move(got), std::move(gone));
    std::string path = device;
    if (path.empty()) {
        auto all = cameras();
        if (all.empty()) {
            why = "There is no camera.";
            return nullptr;
        }
        path = all[0].id;
    }
    if (!path.starts_with("/dev/") || path.find("..") != std::string::npos) {
        why = "There is no such camera.";
        return nullptr;
    }
    auto c = std::make_unique<V4l>();
    c->got_ = std::move(got);
    c->gone_ = std::move(gone);
    if (!c->open(path, w, h, fps, why)) return nullptr;
    return c;
}
