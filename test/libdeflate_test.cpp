#undef NDEBUG // keep asserts in Release builds
#include <libdeflate.hpp>

#include <cassert>
#include <climits>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <initializer_list>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <type_traits>
#include <utility>
#include <vector>
#ifdef _MSC_VER
#include <crtdbg.h>
#endif

// The wrapper must behave exactly like the C API, above all on bad input. libdeflate does not use errno, so the
// libdeflate_result, the sizes and the bytes are all there is to compare.
// Deliberate differences (fixes):
//  1. decompress() reads all gzip members, as gzip -d does; C stops after the first and says nothing about the
//     rest. It is compared with cDecompress, a raw C loop over the members.
//  2. A level outside -1..12 is std::errc::invalid_argument and no memory is not_enough_memory; C: both NULL.
//  3. A moved-from object gives std::errc::invalid_argument. C crashes on NULL; the test never makes those calls.
//  4. An empty span may have a NULL data(): in C that makes a running checksum start again from its first value.
//  5. Output that does not fit in compressInto is errc::insufficient_space; C returns 0.

namespace {

using libdeflate::Bytes;
using libdeflate::errc;
using libdeflate::Format;
using In = libdeflate::span<const std::uint8_t>;
using Out = libdeflate::span<std::uint8_t>;

constexpr Format kFormats[] = {Format::Deflate, Format::Zlib, Format::Gzip};
int compared = 0, errors = 0;

Bytes bytes(std::string_view s) { return Bytes(s.begin(), s.end()); }

Bytes cat(std::initializer_list<Bytes> parts)
{
    Bytes all;
    for (const Bytes& p : parts)
        all.insert(all.end(), p.begin(), p.end());
    return all;
}

// A new vector of exactly n bytes, so that ASan sees a read past its end.
Bytes head(const Bytes& b, std::size_t n) { return Bytes(b.begin(), b.begin() + static_cast<std::ptrdiff_t>(n)); }

Bytes pseudoRandom(std::size_t n, std::uint32_t seed, unsigned values)
{
    Bytes b(n);
    for (std::uint8_t& x : b) {
        seed = seed * 1664525 + 1013904223;
        x = static_cast<std::uint8_t>((seed >> 24) % values);
    }
    return b;
}

// ---- Raw C ----

struct C {
    libdeflate_decompressor* d = libdeflate_alloc_decompressor();
    ~C() { libdeflate_free_decompressor(d); }
};

struct CResult {
    libdeflate_result code;
    std::size_t read;
    Bytes data;
};

CResult cDecompressOne(In in, Format f, std::size_t space)
{
    static const C c;
    Bytes out(space);
    std::size_t read = 0, written = 0;
    const auto call = f == Format::Deflate ? libdeflate_deflate_decompress_ex
                      : f == Format::Zlib  ? libdeflate_zlib_decompress_ex
                                           : libdeflate_gzip_decompress_ex;
    const libdeflate_result r = call(c.d, in.data(), in.size(), out.data(), out.size(), &read, &written);
    if (r != LIBDEFLATE_SUCCESS)
        return {r, 0, {}};
    return {r, read, head(out, written)};
}

CResult cDecompress(const Bytes& in, Format f, std::size_t maxSize) // difference 1
{
    CResult all{LIBDEFLATE_SUCCESS, 0, {}};
    do {
        const CResult one = cDecompressOne(In(in).subspan(all.read), f, maxSize - all.data.size());
        if (one.code != LIBDEFLATE_SUCCESS)
            return {one.code, 0, {}};
        all.read += one.read;
        all.data = cat({all.data, one.data});
    } while (f == Format::Gzip && all.read < in.size());
    return all;
}

Bytes cCompress(const Bytes& in, int level, Format f)
{
    libdeflate_compressor* c = libdeflate_alloc_compressor(level);
    assert(c);
    Bytes out(in.size() * 2 + 100);
    const auto call = f == Format::Deflate ? libdeflate_deflate_compress
                      : f == Format::Zlib  ? libdeflate_zlib_compress
                                           : libdeflate_gzip_compress;
    const std::size_t n = call(c, in.data(), in.size(), out.data(), out.size());
    libdeflate_free_compressor(c);
    assert(n > 0);
    return head(out, n);
}

// ---- Comparisons ----

void sameError(const libdeflate::Error& e, libdeflate_result code)
{
    assert(e.code.category() == libdeflate::category() && e.code.value() == static_cast<int>(code));
    assert(e.message == e.code.message() && e.message != "unknown error");
    ++errors;
}

// One Decompressor for the whole test: it must work after any error.
libdeflate::Decompressor& shared()
{
    static libdeflate::Decompressor d = libdeflate::orThrow(libdeflate::Decompressor::create());
    return d;
}

libdeflate_result sameDecompress(const Bytes& in, Format f, std::size_t space)
{
    const CResult one = cDecompressOne(in, f, space);
    Bytes out(space);
    const auto n = shared().decompressInto(in, out, f);
    assert(n.has_value() == (one.code == LIBDEFLATE_SUCCESS));
    if (n)
        assert(n->read == one.read && n->written == one.data.size() && head(out, n->written) == one.data);
    else
        sameError(n.error(), one.code);

    const CResult all = cDecompress(in, f, space);
    const auto r = shared().decompress(in, f, space);
    assert(r.has_value() == (all.code == LIBDEFLATE_SUCCESS));
    if (r)
        assert(*r == all.data);
    else
        sameError(r.error(), all.code);
    compared += 2;
    return all.code;
}

void sameCompress(const Bytes& in, int level, Format f)
{
    const Bytes expected = cCompress(in, level, f);
    auto c = libdeflate::orThrow(libdeflate::Compressor::create(level));
    assert(c.bound(in.size(), f) >= expected.size());
    for (int twice = 0; twice < 2; ++twice) // the object is reusable
        assert(libdeflate::orThrow(c.compress(in, f)) == expected);

    Bytes out(expected.size());
    assert(libdeflate::orThrow(c.compressInto(in, out, f)) == expected.size() && out == expected);
    for (const std::size_t space : {expected.size() - 1, expected.size() / 2, std::size_t{0}}) {
        Bytes small(space);
        const auto n = c.compressInto(in, small, f);
        assert(!n && n.error().code == errc::insufficient_space); // difference 5
        sameError(n.error(), LIBDEFLATE_INSUFFICIENT_SPACE);
    }
    compared += 6;
}

void testCompress(const std::vector<Bytes>& inputs)
{
    for (const Bytes& in : inputs)
        for (const Format f : kFormats)
            for (int level = -1; level <= 12; ++level)
                sameCompress(in, level, f);

    for (const int level : {INT_MIN, -2, 13, INT_MAX}) { // difference 2
        assert(!libdeflate_alloc_compressor(level));
        const auto c = libdeflate::Compressor::create(level);
        assert(!c && c.error().code == std::errc::invalid_argument && c.error().message != c.error().code.message());
        ++compared, ++errors;
    }

    libdeflate_compressor* c6 = libdeflate_alloc_compressor(6);
    const auto c = libdeflate::orThrow(libdeflate::Compressor::create());
    for (const std::size_t n : {std::size_t{0}, std::size_t{1}, std::size_t{100000}, SIZE_MAX / 2, SIZE_MAX}) {
        assert(c.bound(n, Format::Deflate) == libdeflate_deflate_compress_bound(c6, n));
        assert(c.bound(n, Format::Zlib) == libdeflate_zlib_compress_bound(c6, n));
        assert(c.bound(n, Format::Gzip) == libdeflate_gzip_compress_bound(c6, n));
        compared += 3;
    }
    libdeflate_free_compressor(c6);
}

// create() alone is level 6: on numbered lines the neighbouring levels give other bytes.
void testDefaultLevel()
{
    std::string lines;
    for (int i = 0; i < 3000; ++i)
        lines += "line " + std::to_string(i) + " of the text, value " + std::to_string(i * 7919 % 1000) + "\n";
    const Bytes data = bytes(lines);
    const Bytes six = cCompress(data, 6, Format::Deflate);
    assert(six != cCompress(data, 5, Format::Deflate) && six != cCompress(data, 7, Format::Deflate));
    auto c = libdeflate::orThrow(libdeflate::Compressor::create());
    assert(libdeflate::orThrow(c.compress(data, Format::Deflate)) == six);
}

void testDecompress(const std::vector<Bytes>& inputs)
{
    for (const Bytes& data : inputs)
        for (const Format f : kFormats) {
            const Bytes good = cCompress(data, 6, f);
            for (const std::size_t space : {std::size_t{0}, data.size() / 2, data.size() - (data.empty() ? 0 : 1), data.size(),
                                            data.size() + 1, data.size() * 5 + 7}) {
                const auto expected = space < data.size() ? LIBDEFLATE_INSUFFICIENT_SPACE : LIBDEFLATE_SUCCESS;
                assert(sameDecompress(good, f, space) == expected);
            }
            for (const Format other : kFormats) // most often bad_data, always the same as C
                sameDecompress(good, other, data.size() + 100);
            for (const std::size_t extra : {std::size_t{1}, std::size_t{7}, std::size_t{100}}) { // bytes after the end
                const auto r = sameDecompress(cat({good, Bytes(extra, 0)}), f, data.size());
                assert(r == (f == Format::Gzip ? LIBDEFLATE_BAD_DATA : LIBDEFLATE_SUCCESS));
            }
            if (good.size() > 3000)
                continue;
            for (std::size_t n = 0; n < good.size(); ++n) { // cut at every byte
                // C reads up to 8 zero bytes past the end before it stops: they may overflow a tight limit first.
                assert(sameDecompress(head(good, n), f, data.size() + 1) != LIBDEFLATE_SUCCESS);
                assert(sameDecompress(head(good, n), f, data.size() + 10000) == LIBDEFLATE_BAD_DATA);
            }
            for (std::size_t i = 0; i < good.size(); ++i) // damaged at every byte
                for (const int flip : {0x01, 0x80, 0xFF}) {
                    Bytes bad = good;
                    bad[i] = static_cast<std::uint8_t>(bad[i] ^ flip);
                    sameDecompress(bad, f, data.size() + 1);
                }
        }
    assert(sameDecompress({}, Format::Deflate, 10) == LIBDEFLATE_BAD_DATA);

    // decompress() guesses 4 times the input, then doubles: some of these end one byte short of the limit.
    for (std::size_t n = 1; n <= 600; ++n) {
        const Bytes good = cCompress(Bytes(n, 'x'), 1, Format::Deflate);
        assert(sameDecompress(good, Format::Deflate, n) == LIBDEFLATE_SUCCESS);
        assert(sameDecompress(good, Format::Deflate, n - 1) == LIBDEFLATE_INSUFFICIENT_SPACE);
    }

    // Noise as raw DEFLATE: the decoder gets far into some of it.
    for (std::uint32_t seed = 1; seed <= 3000; ++seed)
        sameDecompress(pseudoRandom(60, seed, 256), Format::Deflate, 500);

    // A bomb: 3 MB from 3 KB. The limit holds, one byte less is an error.
    const Bytes zeros(3000000), bomb = cCompress(zeros, 12, Format::Zlib);
    assert(bomb.size() < 4000);
    assert(sameDecompress(bomb, Format::Zlib, zeros.size()) == LIBDEFLATE_SUCCESS);
    assert(sameDecompress(bomb, Format::Zlib, zeros.size() - 1) == LIBDEFLATE_INSUFFICIENT_SPACE);
}

void testGzipMembers()
{
    const Bytes a = pseudoRandom(700, 1, 4), b = bytes("second"), none;
    const Bytes ga = cCompress(a, 6, Format::Gzip), gb = cCompress(b, 1, Format::Gzip), g0 = cCompress(none, 6, Format::Gzip);
    const Bytes all = cat({ga, g0, gb, g0});
    const std::size_t size = a.size() + b.size();
    const auto r = shared().decompress(all, Format::Gzip, size);
    assert(r && *r == cat({a, b})); // difference 1
    for (const std::size_t space : {std::size_t{0}, a.size() - 1, a.size(), size - 1})
        assert(sameDecompress(all, Format::Gzip, space) == LIBDEFLATE_INSUFFICIENT_SPACE);
    for (std::size_t n = 0; n < all.size(); ++n) {
        const bool whole = n == ga.size() || n == ga.size() + g0.size() || n == all.size() - g0.size();
        assert(sameDecompress(head(all, n), Format::Gzip, size) == (whole ? LIBDEFLATE_SUCCESS : LIBDEFLATE_BAD_DATA));
    }
    // Many members, each much bigger than its stream: the output grows in the middle of the list.
    Bytes many, expected;
    for (int i = 0; i < 50; ++i) {
        many = cat({many, cCompress(Bytes(5000, static_cast<std::uint8_t>(i)), 6, Format::Gzip)});
        expected = cat({expected, Bytes(5000, static_cast<std::uint8_t>(i))});
    }
    assert(libdeflate::orThrow(shared().decompress(many, Format::Gzip, SIZE_MAX)) == expected);
    assert(sameDecompress(many, Format::Gzip, expected.size()) == LIBDEFLATE_SUCCESS);
    assert(sameDecompress(many, Format::Gzip, expected.size() - 1) == LIBDEFLATE_INSUFFICIENT_SPACE);

    // Every optional field of the header, cut at every byte.
    const Bytes body(ga.begin() + 10, ga.end());
    for (int flags = 0; flags < 256; ++flags) {
        Bytes g = head(ga, 10);
        g[3] = static_cast<std::uint8_t>(flags);
        if (flags & 4)
            g = cat({g, {3, 0, 'a', 'b', 'c'}});
        if (flags & 8)
            g = cat({g, {'n', 'a', 'm', 'e', 0}});
        if (flags & 16)
            g = cat({g, {'c', 0}});
        if (flags & 2)
            g = cat({g, {1, 2}}); // a wrong checksum of the header: C does not check it
        const std::size_t header = g.size();
        g = cat({g, body});
        assert(sameDecompress(g, Format::Gzip, a.size()) == (flags < 32 ? LIBDEFLATE_SUCCESS : LIBDEFLATE_BAD_DATA));
        for (std::size_t n = 0; n < header + 20; ++n)
            sameDecompress(head(g, n), Format::Gzip, a.size());
    }
}

void testChecksums()
{
    const Bytes data = pseudoRandom(5000, 3, 256);
    assert(libdeflate::crc32(bytes("123456789")) == 0xCBF43926u && libdeflate::adler32(bytes("Wikipedia")) == 0x11E60398u);
    for (const std::size_t n : {std::size_t{0}, std::size_t{1}, std::size_t{63}, std::size_t{4999}, data.size()}) {
        const In first = In(data).subspan(0, n), rest = In(data).subspan(n);
        assert(libdeflate::crc32(first) == libdeflate_crc32(0, data.data(), n));
        assert(libdeflate::adler32(first) == libdeflate_adler32(1, data.data(), n));
        assert(libdeflate::crc32(rest, libdeflate::crc32(first)) == libdeflate::crc32(data));
        assert(libdeflate::adler32(rest, libdeflate::adler32(first)) == libdeflate::adler32(data));
        compared += 4;
    }
    // Difference 4.
    const std::uint32_t crc = libdeflate::crc32(data), adler = libdeflate::adler32(data);
    assert(libdeflate_crc32(crc, nullptr, 0) == 0 && libdeflate::crc32(In(), crc) == crc);
    assert(libdeflate_adler32(adler, nullptr, 0) == 1 && libdeflate::adler32(In(), adler) == adler);
}

void testLifetime()
{
    static_assert(!std::is_copy_constructible_v<libdeflate::Compressor> &&
                  !std::is_copy_constructible_v<libdeflate::Decompressor>);
    const Bytes data = bytes("moved moved moved");
    auto c = libdeflate::orThrow(libdeflate::Compressor::create());
    auto d = libdeflate::orThrow(libdeflate::Decompressor::create());
    auto c2 = std::move(c);
    auto d2 = std::move(d);
    const Bytes packed = libdeflate::orThrow(c2.compress(data, Format::Zlib));
    assert(libdeflate::orThrow(d2.decompress(packed, Format::Zlib, 100)) == data);

    // Difference 3.
    Bytes out(100);
    const auto moved = [](const libdeflate::Error& e) {
        return e.code == std::errc::invalid_argument && e.message == "the object was moved from";
    };
    assert(c.bound(10, Format::Gzip) == 0);
    assert(moved(c.compress(data, Format::Gzip).error()) && moved(c.compressInto(data, out, Format::Gzip).error()));
    assert(moved(d.decompress(packed, Format::Zlib, 100).error()) &&
           moved(d.decompressInto(packed, out, Format::Zlib).error()));
    c = std::move(c2);
    d = std::move(d2);
    assert(libdeflate::orThrow(d.decompress(libdeflate::orThrow(c.compress(data, Format::Gzip)), Format::Gzip, 17)) == data);

    libdeflate_set_memory_allocator([](std::size_t) -> void* { return nullptr; }, std::free);
    const auto noC = libdeflate::Compressor::create();
    const auto noD = libdeflate::Decompressor::create();
    libdeflate_set_memory_allocator(std::malloc, std::free);
    assert(!noC && noC.error().code == std::errc::not_enough_memory);
    assert(!noD && noD.error().code == std::errc::not_enough_memory);
}

// Text goes in and comes out without a cast; every kind of input gives the same stream.
void testText()
{
    using libdeflate::Input;
    const std::string text = "plain text, plain text";
    const Bytes data = bytes(text);
    const char literal[] = "plain text, plain text"; // its NUL is not data
    auto c = libdeflate::orThrow(libdeflate::Compressor::create());
    const Bytes packed = cCompress(data, 6, Format::Zlib);
    for (const Input in : {Input(text), Input(std::string_view(text)), Input(literal), Input(data), Input(In(data))}) {
        assert(in.size() == text.size());
        assert(libdeflate::orThrow(c.compress(in, Format::Zlib)) == packed);
    }
    assert(libdeflate::orThrow(c.compress("plain text, plain text", Format::Zlib)) == packed);
    const Bytes back = libdeflate::orThrow(shared().decompress(std::string(libdeflate::asText(packed)), Format::Zlib, 100));
    assert(std::string(libdeflate::asText(back)) == text && libdeflate::asText(Bytes()).empty());
    assert(libdeflate::crc32("123456789") == 0xCBF43926u);
    // The pairs are what a span takes in braces.
    assert(libdeflate::orThrow(c.compress({data.data(), data.size()}, Format::Zlib)) == packed);
    assert(libdeflate::orThrow(c.compress({data.data(), data.data() + data.size()}, Format::Zlib)) == packed);

    const std::string zeros("a\0b", 3); // a NUL inside is data
    assert(Input(zeros).size() == 3 && Input(std::string()).empty() && Input().empty());
    const struct {
        char text[3], after[2];
    } noNul = {{'a', 'b', 'c'}, {'d', '\0'}};
    assert(Input(noNul.text).size() == 3); // not read past its end
    assert(Input("a\0b").size() == 3 && Input("").empty()); // only the NUL at the end is not data
    static_assert(!std::is_constructible_v<Input, const char*> && !std::is_constructible_v<Input, char*>);
    static_assert(!std::is_constructible_v<Input, char (&)[8]> && std::is_constructible_v<Input, const char (&)[8]>);
    static_assert(!std::is_constructible_v<Input, std::vector<int>> && !std::is_constructible_v<Input, int>);
}

void testErrors()
{
    const auto text = [](libdeflate::Error e) -> std::string {
        try {
            libdeflate::orThrow(libdeflate::Result<void>(libdeflate::unexpected<libdeflate::Error>(e)));
        } catch (const std::system_error& x) {
            assert(x.code() == e.code);
            return x.what();
        }
        return "";
    };
    const std::error_code bad = errc::bad_data;
    assert(std::string_view(bad.category().name()) == "libdeflate" && bad != std::error_code(1, std::generic_category()));
    assert(text({bad, bad.message()}) == std::system_error(bad).what());
    assert(bad.message() == "invalid, corrupt or truncated data");
    assert(make_error_code(libdeflate::errc::insufficient_space).message() == "the output does not fit in the space allowed");
    assert(make_error_code(libdeflate::errc::short_output).message() == "less output than expected");
    assert(text({bad, "why"}).find("why") == 0);
    assert(libdeflate::category().message(99) == "unknown error");
}

} // namespace

int main()
{
#ifdef _MSC_VER // a failed assert prints and exits instead of opening a dialog
    _set_error_mode(_OUT_TO_STDERR);
    _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
    _CrtSetReportMode(_CRT_ASSERT, _CRTDBG_MODE_FILE);
    _CrtSetReportFile(_CRT_ASSERT, _CRTDBG_FILE_STDERR);
    _CrtSetReportMode(_CRT_ERROR, _CRTDBG_MODE_FILE);
    _CrtSetReportFile(_CRT_ERROR, _CRTDBG_FILE_STDERR);
#endif
    const std::vector<Bytes> inputs = {
        {},
        {0},
        bytes("hello hello hello hello"),
        Bytes(300, 'x'),
        pseudoRandom(2000, 1, 256), // does not compress: stored
        pseudoRandom(2000, 2, 5),   // dynamic Huffman codes
        pseudoRandom(70000, 3, 9),  // over one stored block and over the 32 KB window
    };
    testCompress(inputs);
    testDecompress(inputs);
    testGzipMembers();
    testChecksums();
    testLifetime();
    testText();
    testDefaultLevel();
    testErrors();
    std::printf("OK: %d comparisons with C, %d of them errors\n", compared, errors);
}
