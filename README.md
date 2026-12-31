<p align="center">
  <img width="700" src="docs/logo.svg" alt="libdeflate-cpp: fast deflate for modern C++">
</p>

<p align="center">
  <img src="https://img.shields.io/badge/C%2B%2B-17%20%7C%2023-14b8a6?style=flat-square" alt="C++17 and C++23">
  <img src="https://img.shields.io/badge/libdeflate-1.27-a3e635?style=flat-square" alt="libdeflate 1.27">
  <img src="https://img.shields.io/badge/wrapper-one%20header-0ea5e9?style=flat-square" alt="the wrapper is one header">
  <a href="LICENSE"><img src="https://img.shields.io/badge/license-MIT-3fb950?style=flat-square" alt="MIT license"></a>
</p>

<p align="center">
  <a href="#-quick-start">Quick start</a> ·
  <a href="#-api">API</a> ·
  <a href="#-errors">Errors</a> ·
  <a href="#-differences-from-the-c-api">Differences from C</a>
</p>

<h1></h1>

<img align="right" width="50%" src="docs/typed.svg" alt="The same job: 18 lines in C, 4 with libdeflate-cpp">

**The libdeflate you know, without the pain of C.**

A small C++17/C++23 wrapper for [libdeflate](https://github.com/ebiggers/libdeflate) 1.27, the C library that packs and unpacks whole buffers in the deflate, zlib and gzip formats, faster than zlib.

- **Easy:** one line to pack, one line to unpack.
- **Safe:** C objects free themselves, and a size limit protects you from zip bombs.
- **Clear:** errors are values (`std::expected`), or exceptions with `libdeflate::orThrow`.
- **Small:** one header, C++17 or C++23.

<br clear="right">

## 🚀 Quick start

### Step 1. Add it to your project

<details>
<summary><b>As a subfolder</b></summary>
<br>

```cmake
add_subdirectory(libdeflate-cpp)
target_link_libraries(my_app PRIVATE libdeflate_cpp::libdeflate_cpp)
```

</details>

<details>
<summary><b>As an installed package</b></summary>
<br>

First `cmake --install build --prefix <folder>`, then:

```cmake
find_package(libdeflate_cpp CONFIG REQUIRED) # with -DCMAKE_PREFIX_PATH=<folder>
target_link_libraries(my_app PRIVATE libdeflate_cpp::libdeflate_cpp)
```

The install puts `libdeflate.h`, the library and the two C++17 headers in `libdeflate_cpp` subfolders, so it does not overwrite the files of a system libdeflate.

</details>

### Step 2. Use it

```cpp
#include <libdeflate.hpp>
#include <iostream>
#include <string>

int main()
{
    using libdeflate::Format;
    const std::string text = "The cat sat on the mat. The cat sat on the mat.";

    auto c = libdeflate::Compressor::create(); // once, then for many buffers
    auto d = libdeflate::Decompressor::create();
    if (!c || !d)
        return 1;
    auto packed = c->compress(text, Format::Gzip); // the content of a .gz file
    if (!packed) {
        std::cerr << "compress: " << packed.error().message << '\n';
        return 1;
    }
    auto back = d->decompress(*packed, Format::Gzip, 1 << 20); // at most 1 MiB of output: protects from a zip bomb
    if (!back) {
        std::cerr << "decompress: " << back.error().message << '\n';
        return 1;
    }
    std::cout << text.size() << " -> " << packed->size() << " bytes: " << libdeflate::asText(*back) << '\n';
}
```

Into your own memory, when you know the size of the result, here with exceptions (`orThrow` throws `std::system_error`):

```cpp
void unpackBlock(libdeflate::Decompressor& d, libdeflate::span<const std::uint8_t> block, std::vector<std::uint8_t>& out)
{
    const libdeflate::Sizes n = libdeflate::orThrow(d.decompressInto(block, out, libdeflate::Format::Zlib));
    if (n.written != out.size())
        throw std::system_error(libdeflate::errc::bad_data);
}
```

## ⚖️ libdeflate or zlib

- **libdeflate** when all the data is in memory: blocks in a file, messages, PNG files, small `.gz` files.
- **[zlib-cpp](https://github.com/SzumekPL/zlib-cpp)** when the data comes in parts. libdeflate has no streams.

The formats are the same, so one library can read the output of the other.

## 📖 API

Everything is in the namespace `libdeflate`. `Result<T>` is `std::expected<T, libdeflate::Error>`, `Bytes` is `std::vector<std::uint8_t>`, and `Format` is `Deflate` (no header and no checksum), `Zlib` or `Gzip`.

| Function | What it does |
|---|---|
| `Compressor::create(level = 6)` | an object for compression; level 0 (no compression), 1 (fast) to 12 (the smallest result), −1 means 6 |
| `compress(in, format)` | a whole buffer to new `Bytes` |
| `compressInto(in, out, format)` | the same into the given memory; returns the size |
| `bound(size, format)` | how much space is always enough |
| `Decompressor::create()` | an object for decompression |
| `decompress(in, format, maxSize)` | to new `Bytes`, at most `maxSize` bytes; gzip: all members |
| `decompressInto(in, out, format)` | one stream into the given memory; returns `Sizes{read, written}` |
| `crc32(data, crc = 0)`, `adler32(data, adler = 1)` | checksums, you can also count them part by part |

The input can be any `std::string`, `std::string_view`, string literal, or a `std::vector`, `std::array` or `span` of bytes, without a cast. A plain `char*` pointer does not compile, because it does not say how much data there is: use `std::string_view(p, n)`. `asText(bytes)` shows the result as text (`std::string_view`).

You can only move the objects. Do not use one object from two threads at the same time.

## 🚨 Errors

`Error` has a `code` (`std::error_code`) and a `message`.

| Code | When |
|---|---|
| `libdeflate::errc::bad_data` | the data is damaged, cut or in another format; C does not say which |
| `libdeflate::errc::insufficient_space` | the result does not fit in `maxSize` or in the given memory |
| `std::errc::invalid_argument` | a level outside −1..12; an object after a move |
| `std::errc::not_enough_memory` | C did not get memory for the object |

Damaged or cut data can go over the limit first and give `insufficient_space`, the same as in C. The `Deflate` format has no checksum, so damaged data often gives a wrong result without an error.

## 🔍 Differences from the C API

These differences from C are there on purpose:

<details>
<summary><b>Show all 5 differences</b></summary>
<br>

1. `decompress` reads all gzip members, like `gzip -d`. C stops after the first one and says nothing about the rest. Bytes that are not a gzip member are `bad_data`. In `Deflate` and `Zlib`, bytes after the end are ignored, as in C.
2. A wrong level and no memory are two different errors. In C both give `NULL`.
3. An object after a move gives an error. C crashes on `NULL`.
4. An empty part does not change the checksum. In C a `NULL` pointer starts the count again.
5. Not enough space in `compressInto` is the error `insufficient_space`. C returns 0.

</details>

## 🔧 For developers

<details>
<summary><b>Build and test</b></summary>
<br>

You need CMake 3.24 or newer, a C++17 compiler (MSVC 2022, GCC, Clang) and Git. CMake downloads libdeflate (git, the release tag from the first `GIT_TAG` in `CMakeLists.txt`) and builds only the static library. It also downloads two headers that replace missing types in C++17: [tl::expected](https://github.com/TartanLlama/expected) v1.3.1 and [span-lite](https://github.com/martinmoene/span-lite) v0.11.0. C++23 does not use them.

```powershell
cmake -S . -B build -G "Visual Studio 17 2022" -A x64
```

```powershell
cmake --build build --config Release
```

```powershell
ctest --test-dir build -C Release --output-on-failure
```

</details>

<details>
<summary><b>CI</b></summary>
<br>

- **CI** (`.github/workflows/ci.yml`) builds the project and runs the tests on every push to `main` and every PR: GCC and Clang on Ubuntu, MSVC on Windows, in Debug and Release (C++23), GCC in C++17, and GCC with ASan and UBSan (leaks, double free, access outside a buffer, undefined behavior). After the tests it installs the package and builds `test/consumer` with `find_package`, like another project would.
- **Upstream** (`.github/workflows/upstream.yml`) checks every Monday if there is a newer libdeflate release tag. If yes, it updates the first `GIT_TAG`, builds, runs the tests and opens an issue `Upstream <tag>: tests passed/failed` with the result and a ready change for `CMakeLists.txt` (one issue for each release). You can also start it by hand (Actions → Upstream → Run workflow).

</details>

## 🚧 Limits

- Not supported: streams and dictionaries (libdeflate does not have them) and your own allocators.
- `decompress` does not know the size of the result: it starts with 4 times the input, and when this is not enough, it unpacks the stream again into memory that is two times bigger. When you know the size, use `decompressInto`.
- `Bytes` is a normal `std::vector`: when there is no memory for the result, it throws `std::bad_alloc`.

## 📄 License

libdeflate uses the MIT license and is linked statically here. The wrapper itself uses the MIT license (file `LICENSE`). The two C++17 headers installed with the package have their own licenses: tl::expected CC0, span-lite Boost Software License 1.0.

---

🤖 AI model used: Claude Opus 5.6 eXtra
