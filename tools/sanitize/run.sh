#!/bin/bash
set -e
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
cd "$ROOT"
mkdir -p build/sanitize

echo "=== ASan + UBSan harness ==="
SYMS='-Dmemcpy=nyon_memcpy -Dmemmove=nyon_memmove -Dmemset=nyon_memset -Dmemchr=nyon_memchr -Dstrlen=nyon_strlen -Dstrcmp=nyon_strcmp -Dstrncmp=nyon_strncmp'

gcc -g -O1 -fno-omit-frame-pointer -fsanitize=address,undefined \
    -fsanitize-recover=undefined \
    -I src $SYMS \
    tools/sanitize/harness.c \
    src/kernel/lib/string.c \
    src/kernel/block/block.c \
    -o build/sanitize/harness
ASAN_OPTIONS=detect_leaks=0 UBSAN_OPTIONS=print_stacktrace=1 \
    ./build/sanitize/harness

echo "=== MSan harness (pure string routines) ==="
cat > build/sanitize/msan_main.c <<'EOF'
#include <stdio.h>
#include <stdint.h>
#include <string.h>
void *nyon_memcpy(void *, const void *, size_t);
void *nyon_memmove(void *, const void *, size_t);
void *nyon_memset(void *, int, size_t);
void __msan_unpoison(const volatile void *, size_t);
int main(void) {
    unsigned char a[32], b[32];
    nyon_memset(a, 0x5A, sizeof a);
    __msan_unpoison(a, sizeof a);
    nyon_memcpy(b, a, sizeof a);
    __msan_unpoison(b, sizeof b);
    if (memcmp(a, b, sizeof a)) return 1;
    nyon_memmove(a + 1, a, 20);
    __msan_unpoison(a, sizeof a);
    printf("msan harness: PASSED\n");
    return 0;
}
EOF
clang -g -O1 -fno-omit-frame-pointer -fsanitize=memory \
    -fsanitize-memory-track-origins=2 \
    -I src $SYMS \
    build/sanitize/msan_main.c \
    src/kernel/lib/string.c \
    -o build/sanitize/msan_harness
./build/sanitize/msan_harness
