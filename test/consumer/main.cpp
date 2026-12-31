#ifdef _WIN32
#include <windows.h> // without NOMINMAX on purpose: its min/max macros must not break libdeflate.hpp
#endif
#include <libdeflate.hpp>

int main()
{
    const libdeflate::Bytes data(1000, 'x');
    auto c = libdeflate::Compressor::create();
    auto d = libdeflate::Decompressor::create();
    if (!c || !d)
        return 1;
    const auto packed = c->compress(data, libdeflate::Format::Gzip);
    if (!packed)
        return 1;
    const auto back = d->decompress(*packed, libdeflate::Format::Gzip, data.size());
    return back && *back == data ? 0 : 1;
}
