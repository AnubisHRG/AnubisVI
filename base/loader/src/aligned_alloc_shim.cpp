#include <cstddef>
#include <cstdlib>

/* The console C library does not export aligned_alloc, although the payload SDK stub claims it
 * does, so an unresolved import stops the payload before it starts. libc++'s aligned operator new
 * needs it; posix_memalign, which the console does export, does the same work. Newer payload SDKs
 * provide this shim themselves, in which case this file is not needed. */

extern "C" int posix_memalign(void **, std::size_t, std::size_t);

extern "C" void *aligned_alloc(std::size_t alignment, std::size_t size) {
    if (alignment < sizeof(void *)) {
        alignment = sizeof(void *);
    }
    void *pointer = nullptr;
    return posix_memalign(&pointer, alignment, size) == 0 ? pointer : nullptr;
}
