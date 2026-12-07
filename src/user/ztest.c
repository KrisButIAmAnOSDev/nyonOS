#include <stdio.h>
#include <string.h>
#include <zlib.h>

int main(void) {
    const char *src = "hello zlib on nyonOS, hello zlib on nyonOS";
    unsigned long slen = strlen(src) + 1;
    unsigned long clen = compressBound(slen);
    unsigned char compressed[256], out[256];

    int r = compress2(compressed, &clen, (const Bytef *)src, slen, Z_BEST_COMPRESSION);
    printf("ZLIB: compress rc=%d %lu -> %lu\n", r, slen, clen);
    if (r != Z_OK) return 1;

    unsigned long olen = sizeof out;
    r = uncompress(out, &olen, compressed, clen);
    printf("ZLIB: uncompress rc=%d %s\n", r, r == Z_OK ? (char *)out : "FAILED");
    return r == Z_OK && !strcmp(out, src) ? 0 : 1;
}
