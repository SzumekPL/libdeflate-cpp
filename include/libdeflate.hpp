#pragma once
// C++17/C++23 RAII wrapper for libdeflate 1.27: compresses and decompresses whole buffers in the raw DEFLATE,
// zlib and gzip formats, faster than zlib. No streaming: all the data must be in memory. Errors carry the
// LIBDEFLATE_* result (libdeflate::errc) as std::error_code.

#include <libdeflate.h>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <system_error>
#include <type_traits>
#include <utility>
#include <vector>

namespace libdeflate {

// Everything up to Bytes is shared by the C++17 and C++23 variants below: one category object, so error codes
// compare equal in a program that mixes both standards.

// The values of enum libdeflate_result: e.code == libdeflate::errc::bad_data.
enum class errc {
    bad_data = LIBDEFLATE_BAD_DATA,
    short_output = LIBDEFLATE_SHORT_OUTPUT, // never given here: the wrapper always asks for the real size
    insufficient_space = LIBDEFLATE_INSUFFICIENT_SPACE,
};

} // namespace libdeflate

template <>
struct std::is_error_code_enum<libdeflate::errc> : std::true_type {};

namespace libdeflate {

// name() "libdeflate". The library has no texts for its results: message() is this table.
inline const std::error_category& category() noexcept
{
    struct Category : std::error_category {
        const char* name() const noexcept override { return "libdeflate"; }
        std::string message(int c) const override
        {
            switch (static_cast<errc>(c)) {
            case errc::bad_data: return "invalid, corrupt or truncated data";
            case errc::short_output: return "less output than expected";
            case errc::insufficient_space: return "the output does not fit in the space allowed";
            }
            return "unknown error";
        }
    };
    static const Category c;
    return c;
}

inline std::error_code make_error_code(errc e) noexcept { return {static_cast<int>(e), category()}; }

struct Error {
    std::error_code code; // compare: e.code == libdeflate::errc::bad_data
    std::string message;  // code.message(), or a clearer text for the errors the wrapper itself finds
};

enum class Format {
    Deflate, // raw: no header and no checksum, so damaged data may decompress to wrong bytes without an error
    Zlib,    // Adler-32
    Gzip,    // CRC-32 and the size; the format of .gz files
};

// What Decompressor::decompressInto did.
struct Sizes {
    std::size_t read;    // bytes of the input that belong to the stream; the next one may start after them
    std::size_t written; // bytes of the output
};

using Bytes = std::vector<std::uint8_t>;

} // namespace libdeflate

// C++23: std::expected and std::span. Older: the header-only tl::expected and span-lite (which
// itself uses std::span in C++20), fetched by CMake and installed next to this header.
// Each variant opens its own inline namespace, so a program mixing C++17 and C++23 targets gets
// distinct symbols instead of one inline function name with two different return types.
#if __has_include(<version>)
#include <version>
#endif
#if defined(__cpp_lib_expected) && __cpp_lib_expected >= 202202L
#include <expected>
#include <span>
namespace libdeflate { inline namespace cxx23 {
using std::expected;
using std::span;
using std::unexpected;
#else
#include <nonstd/span.hpp>
#include <tl/expected.hpp>
namespace libdeflate { inline namespace cxx17 {
using nonstd::span;
using tl::expected;
using tl::unexpected;
#endif

template <class T>
using Result = expected<T, Error>;

// The exception API for every function: throws std::system_error(code, message).
template <class T>
T orThrow(Result<T> r)
{
    if (!r) {
        const Error& e = r.error();
        if (e.message == e.code.message())
            throw std::system_error(e.code); // what() would repeat the same text twice
        throw std::system_error(e.code, e.message);
    }
    if constexpr (!std::is_void_v<T>)
        return std::move(*r);
}

// What every function reads: a std::string, std::string_view or literal (without the NUL at its end), a std::vector, std::array
// or span of std::uint8_t. Does not own the bytes: like a std::string_view, it is for parameters.
class Input : public span<const std::uint8_t> {
    using Span = span<const std::uint8_t>;

public:
    Input() = default;

    template <class T, std::enable_if_t<std::is_convertible_v<const T&, Span>, int> = 0>
    Input(const T& data) : Span(data)
    {
    }

    // Classes only. Not a char*: in f(p, n) the size n would be taken for the next parameter. Say
    // std::string_view(p, n).
    template <class T, std::enable_if_t<std::is_class_v<T> && !std::is_convertible_v<const T&, Span> &&
                                            std::is_convertible_v<const T&, std::string_view>, int> = 0>
    Input(const T& text)
        : Span(reinterpret_cast<const std::uint8_t*>(std::string_view(text).data()), std::string_view(text).size())
    {
    }

    // A literal or a constant array: all of it, but for one NUL at its end. A NUL inside is data.
    template <std::size_t N>
    Input(const char (&text)[N]) : Input(std::string_view(text, text[N - 1] == '\0' ? N - 1 : N))
    {
    }

    // A buffer, not text: say how much of it is data, std::string_view(buf, n).
    template <std::size_t N>
    Input(char (&)[N]) = delete;

    // {pointer, size} and {first, last}, as for a span.
    template <class It, std::enable_if_t<std::is_constructible_v<Span, It, std::size_t>, int> = 0>
    Input(It first, std::size_t size) : Span(first, size)
    {
    }
    template <class It, class End,
              std::enable_if_t<!std::is_integral_v<End> && std::is_constructible_v<Span, It, End>, int> = 0>
    Input(It first, End last) : Span(first, last)
    {
    }
};

// Decompressed bytes as text, without a copy: std::string s(asText(bytes)). Valid as long as the bytes.
inline std::string_view asText(span<const std::uint8_t> bytes) noexcept
{
    return {reinterpret_cast<const char*>(bytes.data()), bytes.size()};
}

namespace detail {

inline unexpected<Error> fail(std::error_code e) { return unexpected<Error>(Error{e, e.message()}); }
inline unexpected<Error> fail(std::errc e, const char* why)
{
    return unexpected<Error>(Error{std::make_error_code(e), why});
}
// C does not check its object for NULL (it would crash), so the wrapper does.
inline unexpected<Error> movedFrom() { return fail(std::errc::invalid_argument, "the object was moved from"); }

// Never NULL, which an empty span may hold: the checksums of C would start again from their first value.
inline const std::uint8_t* notNull(Input s) noexcept
{
    static const std::uint8_t none = 0;
    return s.empty() ? &none : s.data();
}

struct Free {
    void operator()(libdeflate_compressor* c) const noexcept { libdeflate_free_compressor(c); }
    void operator()(libdeflate_decompressor* d) const noexcept { libdeflate_free_decompressor(d); }
};

} // namespace detail

// Owns a libdeflate_compressor; move-only. Make one and use it many times: creating it costs more than
// compressing a short buffer. One object must not be used from two threads at the same time.
// After a move from it every call gives std::errc::invalid_argument, and bound() 0.
class Compressor {
public:
    // level: 1 fast .. 6 default .. 12 slowest and smallest, 0 only stores, -1 is 6.
    // Errors: std::errc::invalid_argument (another level), not_enough_memory.
    static Result<Compressor> create(int level = 6)
    {
        if (level < -1 || level > 12) // C gives NULL for both errors
            return detail::fail(std::errc::invalid_argument, "the compression level is not in -1..12");
        Compressor c(libdeflate_alloc_compressor(level));
        if (!c.ctx_)
            return detail::fail(std::make_error_code(std::errc::not_enough_memory));
        return c;
    }

    // Compresses all of `in` into one stream. Like any std::vector, the output can throw std::bad_alloc.
    Result<Bytes> compress(Input in, Format format)
    {
        Bytes out(bound(in.size(), format));
        const auto n = compressInto(in, out, format);
        if (!n)
            return unexpected<Error>(n.error());
        out.resize(*n);
        out.shrink_to_fit(); // the buffer was sized for the worst case; the output is usually far smaller
        return out;
    }

    // The same into the caller's memory, which must not overlap `in`; gives the size of the stream. With
    // out.size() == in.size() - 1 it tells whether compressing is worth it at all.
    // Errors: insufficient_space (never with bound() bytes; what is in `out` is then undefined).
    Result<std::size_t> compressInto(Input in, span<std::uint8_t> out, Format format)
    {
        if (!ctx_)
            return detail::movedFrom();
        const auto call = format == Format::Deflate ? libdeflate_deflate_compress
                          : format == Format::Zlib  ? libdeflate_zlib_compress
                                                    : libdeflate_gzip_compress;
        const std::size_t n = call(ctx_.get(), detail::notNull(in), in.size(), out.data(), out.size());
        if (n == 0)
            return detail::fail(errc::insufficient_space);
        return n;
    }

    // The largest possible size of the stream for `size` bytes of input.
    std::size_t bound(std::size_t size, Format format) const noexcept
    {
        const auto call = format == Format::Deflate ? libdeflate_deflate_compress_bound
                          : format == Format::Zlib  ? libdeflate_zlib_compress_bound
                                                    : libdeflate_gzip_compress_bound;
        return ctx_ ? call(ctx_.get(), size) : 0;
    }

private:
    explicit Compressor(libdeflate_compressor* c) noexcept : ctx_(c) {}
    std::unique_ptr<libdeflate_compressor, detail::Free> ctx_;
};

// Owns a libdeflate_decompressor; move-only. Use one many times, also after an error, but not from two
// threads at the same time. After a move from it every call gives std::errc::invalid_argument.
class Decompressor {
public:
    // Errors: std::errc::not_enough_memory.
    static Result<Decompressor> create()
    {
        Decompressor d(libdeflate_alloc_decompressor());
        if (!d.ctx_)
            return detail::fail(std::make_error_code(std::errc::not_enough_memory));
        return d;
    }

    // Decompresses `in` into at most maxSize bytes: a short stream can hold a thousand times its size.
    // Gzip: all members one after another, as in a .gz file made by joining others; anything else between or
    // after them is bad_data. Deflate and Zlib: bytes after the end of the stream are ignored, as in C.
    // If you know the exact size, decompressInto is faster: this one starts with a guess and, when the output
    // does not fit, decompresses the stream again into twice as much.
    // Errors: insufficient_space (over maxSize), bad_data (corrupt, truncated or another format: C does not tell
    // which). Damaged or truncated data can also run over maxSize first and give insufficient_space.
    // Like any std::vector, the output can throw std::bad_alloc.
    Result<Bytes> decompress(Input in, Format format, std::size_t maxSize)
    {
        const auto times = [maxSize](std::size_t n, std::size_t k) { return n > maxSize / k ? maxSize : n * k; };
        Bytes out(times(in.size(), 4));
        std::size_t used = 0;
        for (;;) {
            const auto n = decompressInto(in, span<std::uint8_t>(out.data() + used, out.size() - used), format);
            if (n) {
                used += n->written;
                in = in.subspan(n->read);
                if (format != Format::Gzip || in.empty())
                    break;
            } else if (n.error().code == errc::insufficient_space && out.size() < maxSize) {
                out.resize(times(out.size(), 2));
            } else {
                return unexpected<Error>(n.error());
            }
        }
        out.resize(used);
        out.shrink_to_fit();
        return out;
    }

    // Decompresses the one stream (Gzip: member) at the start of `in` into the caller's memory, which must not
    // overlap it. Errors: insufficient_space (out is too small), bad_data; what is in `out` is then undefined.
    Result<Sizes> decompressInto(Input in, span<std::uint8_t> out, Format format)
    {
        if (!ctx_)
            return detail::movedFrom();
        const auto call = format == Format::Deflate ? libdeflate_deflate_decompress_ex
                          : format == Format::Zlib  ? libdeflate_zlib_decompress_ex
                                                    : libdeflate_gzip_decompress_ex;
        Sizes n{};
        const libdeflate_result r =
            call(ctx_.get(), detail::notNull(in), in.size(), out.data(), out.size(), &n.read, &n.written);
        if (r != LIBDEFLATE_SUCCESS)
            return detail::fail(static_cast<errc>(r));
        return n;
    }

private:
    explicit Decompressor(libdeflate_decompressor* d) noexcept : ctx_(d) {}
    std::unique_ptr<libdeflate_decompressor, detail::Free> ctx_;
};

// Checksums. For data in pieces give the result of the last piece as the second argument.
inline std::uint32_t crc32(Input data, std::uint32_t crc = 0) noexcept
{
    return libdeflate_crc32(crc, detail::notNull(data), data.size());
}
inline std::uint32_t adler32(Input data, std::uint32_t adler = 1) noexcept
{
    return libdeflate_adler32(adler, detail::notNull(data), data.size());
}

}} // namespace libdeflate::cxx23 or libdeflate::cxx17
