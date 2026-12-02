// tools/ndraw/test: maps a game_code.py blob at its image offsets (x86-64 Linux), so the game's own functions in it
// can be called natively. The __stack_chk_guard GOT entry points at a guard of the test's; other GOT entries the
// test fills itself (GotSet).
#pragma once

#include <sys/mman.h>

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <vector>

namespace GameCode {

constexpr std::uintptr_t kBase = 0x300000000ull; // image offset 0
constexpr std::size_t kSpan = 0x1520000;          // through the zero rect at 0x1519000
inline std::uint64_t guard = 0x5eed5eed5eed5eedull;

inline std::uint8_t* Map(const char* path) {
    std::ifstream in(path, std::ios::binary);
    const std::vector<char> blob((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    if (blob.size() < 12 || std::memcmp(blob.data(), "B4SCODE1", 8)) {
        std::fprintf(stderr, "%s: not a game_code.py blob\n", path);
        std::exit(2);
    }
    void* p = mmap(reinterpret_cast<void*>(kBase), kSpan, PROT_READ | PROT_WRITE | PROT_EXEC,
                   MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
    if (p != reinterpret_cast<void*>(kBase)) {
        std::perror("mmap");
        std::exit(2);
    }
    auto* image = static_cast<std::uint8_t*>(p);
    std::uint32_t count;
    std::memcpy(&count, blob.data() + 8, 4);
    std::size_t pos = 12;
    for (std::uint32_t i = 0; i < count; ++i) {
        std::uint64_t offset, size;
        std::memcpy(&offset, blob.data() + pos, 8);
        std::memcpy(&size, blob.data() + pos + 8, 8);
        pos += 16;
        if (offset + size > kSpan || pos + size > blob.size()) {
            std::fprintf(stderr, "%s: bad range %#llx+%#llx\n", path, (unsigned long long)offset,
                         (unsigned long long)size);
            std::exit(2);
        }
        std::memcpy(image + offset, blob.data() + pos, size);
        pos += size;
    }
    const std::uint64_t got = reinterpret_cast<std::uint64_t>(&guard);
    std::memcpy(image + 0x13fc300, &got, 8);
    return image;
}

inline void GotSet(std::uint8_t* image, std::uint64_t slot, const void* function) {
    const std::uint64_t v = reinterpret_cast<std::uint64_t>(function);
    std::memcpy(image + slot, &v, 8);
}

} // namespace GameCode
