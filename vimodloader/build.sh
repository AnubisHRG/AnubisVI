#!/bin/sh
# Builds VIModLoader with the changes in fixes/ and openleonida.patch:
# build.sh <folder to work in> <file to make> <folder of the menu on the console>
set -eu

here=$(cd "$(dirname "$0")" && pwd)
mkdir -p "$1" "$(dirname "$2")"
work=$(cd "$1" && pwd)
out=$(cd "$(dirname "$2")" && pwd)/$(basename "$2")
log=$work/build.log

fail() {
    echo "vimodloader: $1" >&2
    exit 1
}

llvm=${LLVM18:-$(brew --prefix llvm@18 2>/dev/null || echo /usr/lib/llvm-18)}
[ -x "$llvm/bin/clang" ] || fail "it needs LLVM 18: brew install llvm@18, or LLVM18=<folder>, or VIMODLOADER=0 to build without it"
[ -d "${PS5_PAYLOAD_SDK:-}" ] || fail "it needs PS5_PAYLOAD_SDK"

rm -rf "$work/source"
mkdir -p "$work/source" "$work/objects"
git -C "$here/source" archive HEAD | tar -x -C "$work/source"

# Without the ceiling, git would look for these files in the repository around them, and change nothing.
for patch in "$here"/fixes/*.patch "$here/openleonida.patch"; do
    [ -f "$patch" ] || continue
    GIT_CEILING_DIRECTORIES=$work git -C "$work/source" apply "$patch" ||
        fail "$(basename "$patch") does not fit this version of VIModLoader"
done

echo "#define MENU_FOLDER \"$3\"" > "$work/source/payload/menu_folder.h"

# AnubisVI: honour LLVM18 where VIModLoader hardcodes /usr/lib/llvm-18.
grep -rl "/usr/lib/llvm-18" "$work/source/payload" | while read -r f; do sed -i "s|/usr/lib/llvm-18|$llvm|g" "$f"; done
# AnubisVI: clang 23 compatibility
grep -rlE "\b(atoi|atof|strtol|strtoul|strtod|malloc|free|abs)\(" "$work/source" --include='*.cpp' | while read -r f; do grep -q "stdlib.h" "$f" || sed -i '1i #include <stdlib.h>' "$f"; done
sed -i 's|#include <string.h>|#include <stdlib.h>\n#include <string.h>|' "$work/source/port/pe/png_write.cpp" "$work/source/port/web/picture.cpp"
sed -i 's|void __libcpp_verbose_abort(const char\* format, ...)|void __libcpp_verbose_abort(const char* format, ...) noexcept|' "$work/source/port/rt/cxx.cpp"

cat >> "$work/source/port/rt/cxx.cpp" <<EOF
// AnubisVI: libc++ 23 headers reference __hash_memory; provide it (FNV-1a).
extern "C" size_t anubis_hash_memory(const void* p, size_t n) noexcept {
    const unsigned char* b = static_cast<const unsigned char*>(p);
    size_t h = 1469598103934665603ULL;
    for (size_t i = 0; i < n; i++) { h ^= b[i]; h *= 1099511628211ULL; }
    return h;
}
extern "C" size_t _ZNSt3__113__hash_memoryEPKvm(const void*, size_t) noexcept __attribute__((alias("anubis_hash_memory")));
EOF



# AnubisVI: Frank SDK kernel.h declaration types.
sed -i 's|extern intptr_t KERNEL_ADDRESS_DMAP_BASE;|extern const unsigned long KERNEL_ADDRESS_DMAP_BASE;|' "$work/source/payload/gamemem.h"
sed -i 's|int kernel_proc_getpaddr(pid_t pid, intptr_t addr, uint64_t\* physical, uint64_t\* left);|int kernel_proc_getpaddr(int pid, unsigned long addr, unsigned long* physical, unsigned long* left);|' "$work/source/payload/gamemem.h"


cat >> "$work/source/payload/manage/files.cpp" <<EOF
extern "C" int __cxa_thread_atexit(void (*)(void*), void*, void*) noexcept { return 0; }
EOF

# What it downloads stays for the next build, until it wants other versions.
downloads=$work/downloads-$(cksum < "$work/source/dependencies.sh" | cut -d ' ' -f 1)
mkdir -p "$downloads/ref" "$downloads/mods"
ln -s "$downloads/ref" "$downloads/mods" "$work/source/"
sh "$work/source/dependencies.sh" > "$log" 2>&1 || { tail -n 20 "$log" >&2; fail "its downloads failed"; }

# On a Mac, clang adds the headers of the Mac itself, also when it builds for the console. An empty folder in their
# place goes first, so that a folder that the build names still counts.
mkdir -p "$work/no-headers"
export CCC_OVERRIDE_OPTIONS="# ^--sysroot=$work/no-headers"

# The options of the make that runs this are not meant for the other one.
unset MAKEFLAGS MFLAGS MAKELEVEL
LLVM_CONFIG=$llvm/bin/llvm-config make -C "$work/source" PS5_PAYLOAD_SDK="$PS5_PAYLOAD_SDK" TMPDIR="$work/objects" \
    >> "$log" 2>&1 || { grep -n 'error' "$log" | tail -n 20 >&2; fail "the build failed: $log"; }

cp "$work"/source/out/consola/vimodloader/*.elf "$out"
