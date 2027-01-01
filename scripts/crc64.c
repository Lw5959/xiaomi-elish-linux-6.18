/* CRC-64/XZ (阿里云 OSS x-oss-hash-crc64ecma 所用多项式 0xC96C5795D7870F42 反射)
 * 用法: crc64 <file>
 */
#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>

static uint64_t table[256];

int main(int argc, char **argv) {
    if (argc < 2) { fprintf(stderr, "usage: %s file\n", argv[0]); return 2; }
    for (int i = 0; i < 256; i++) {
        uint64_t c = i;
        for (int j = 0; j < 8; j++)
            c = (c & 1) ? (c >> 1) ^ 0xC96C5795D7870F42ULL : c >> 1;
        table[i] = c;
    }
    FILE *f = fopen(argv[1], "rb");
    if (!f) { perror("open"); return 1; }
    static unsigned char buf[1 << 20];
    uint64_t crc = ~0ULL;
    size_t n;
    while ((n = fread(buf, 1, sizeof buf, f)) > 0)
        for (size_t i = 0; i < n; i++)
            crc = table[(crc ^ buf[i]) & 0xFF] ^ (crc >> 8);
    fclose(f);
    printf("%llu\n", (unsigned long long)~crc);
    return 0;
}
