// What the files for Windows share.
#pragma once
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <windows.h>
#include <objbase.h>

#include <string>
#include <string_view>
#include <utility>

// Windows speaks UTF-16; everything of ours is UTF-8.
std::wstring wide(std::string_view text);
std::string narrow(std::wstring_view text);

// Holds one reference to a COM object.
template <class T>
class Com {
  public:
    Com() = default;
    Com(const Com& o) : p_(o.p_) { if (p_) p_->AddRef(); }
    Com(Com&& o) noexcept : p_(std::exchange(o.p_, nullptr)) {}
    ~Com() { reset(); }
    Com& operator=(Com o) noexcept
    {
        std::swap(p_, o.p_);
        return *this;
    }
    void reset()
    {
        if (auto p = std::exchange(p_, nullptr)) p->Release();
    }
    T* get() const { return p_; }
    T* operator->() const { return p_; }
    explicit operator bool() const { return p_ != nullptr; }
    // For functions that hand an object out: lets go of the old one first.
    T** out()
    {
        reset();
        return &p_;
    }
    void** out_void() { return reinterpret_cast<void**>(out()); }

  private:
    T* p_ = nullptr;
};

// COM without a home thread, for as long as this lives. Each thread that uses COM has one.
class Mta {
  public:
    Mta() : good_(SUCCEEDED(CoInitializeEx(nullptr, COINIT_MULTITHREADED))) {}
    ~Mta() { if (good_) CoUninitialize(); }
    Mta(const Mta&) = delete;

  private:
    bool good_;
};
