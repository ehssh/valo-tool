#pragma once
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>
#include <Unknwn.h>

/* minimal COM smart pointer (avoids a WRL dependency) */
template<class T>
class Com
{
public:
    Com() = default;
    ~Com() { Reset(); }
    Com(const Com&) = delete;
    Com& operator=(const Com&) = delete;
    T*  Get() const { return p_; }
    T*  operator->() const { return p_; }
    T** Put() { Reset(); return &p_; }
    explicit operator bool() const { return p_ != nullptr; }
    void Reset() { if (p_) { p_->Release(); p_ = nullptr; } }
    template<class U> HRESULT As(Com<U>& out) const { return p_->QueryInterface(__uuidof(U), (void**)out.Put()); }
private:
    T* p_ = nullptr;
};
