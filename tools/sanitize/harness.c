#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <stdbool.h>

void *nyon_memcpy(void *d, const void *s, size_t n);
void *nyon_memmove(void *d, const void *s, size_t n);
void *nyon_memset(void *d, int c, size_t n);
void *nyon_memchr(const void *s, int c, size_t n);
size_t nyon_strlen(const char *s);
int nyon_strcmp(const char *a, const char *b);
int nyon_strncmp(const char *a, const char *b, size_t n);

#include "kernel/block/block.h"
#include "drivers/ata/ata.h"

void kprintf(uint32_t attr, const char *fmt, ...) { (void)attr; (void)fmt; }

static ata_drive_t fake_drive = { .present = true, .sectors = 1024 };
ata_drive_t *ata_get_drive(int i) { return i == 0 ? &fake_drive : NULL; }
bool ata_read_sectors(int d, uint32_t l, uint16_t c, void *b) { (void)d;(void)l;(void)c;(void)b; return false; }
bool ata_write_sectors(int d, uint32_t l, uint16_t c, const void *b) { (void)d;(void)l;(void)c;(void)b; return false; }
bool ata_flush_sectors(int d) { (void)d; return false; }

static uint8_t disk[1024 * 512];

static bool disk_read(void *ctx, uint64_t lba, uint32_t count, void *buf) {
    (void)ctx;
    if (lba + count > 1024) return false;
    memcpy(buf, disk + lba * 512, count * 512);
    return true;
}

static void wr16(uint8_t *p, uint16_t v) { p[0] = v & 0xff; p[1] = v >> 8; }
static void wr32(uint8_t *p, uint32_t v) { for (int i = 0; i < 4; i++) p[i] = (v >> (i * 8)) & 0xff; }
static void wr64(uint8_t *p, uint64_t v) { for (int i = 0; i < 8; i++) p[i] = (v >> (i * 8)) & 0xff; }

static int failures;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); failures++; } } while (0)

static void test_string(void) {
    char a[64], b[64];
    nyon_memset(a, 0xAB, sizeof a);
    nyon_memcpy(b, a, sizeof a);
    CHECK(memcmp(a, b, sizeof a) == 0);

    nyon_memset(a, 0, sizeof a);
    for (int i = 0; i < 64; i++) a[i] = (char)i;
    nyon_memmove(a + 4, a, 40);
    for (int i = 0; i < 40; i++) CHECK((unsigned char)a[4 + i] == (unsigned char)i);

    nyon_memmove(a, a + 4, 40);
    for (int i = 0; i < 40; i++) CHECK((unsigned char)a[i] == (unsigned char)i);

    nyon_memset(a, 0x5A, 32);
    for (int i = 0; i < 32; i++) CHECK((unsigned char)a[i] == 0x5A);
    CHECK(nyon_memchr(a, 0x5A, 32) == a);
    CHECK(nyon_strlen("hello") == 5);
    CHECK(nyon_strcmp("abc", "abd") < 0);
    CHECK(nyon_strncmp("abc", "abd", 2) == 0);
}

static void test_mbr(void) {
    memset(disk, 0, sizeof disk);
    uint8_t *mbr = disk;
    mbr[510] = 0x55; mbr[511] = 0xAA;
    uint8_t *e = mbr + 446;
    e[0] = 0x80; e[4] = 0x0C;
    wr32(e + 8, 10); wr32(e + 12, 100);
    e += 16;
    e[4] = 0x83;
    wr32(e + 8, 120); wr32(e + 12, 200);

    block_device_t dev = { .sector_size = 512, .sector_shift = 9, .sector_count = 1024, .read = disk_read };
    mbr_entry_t ents[4];
    int n = mbr_parse(&dev, ents, 4);
    CHECK(n == 2);
    if (n == 2) {
        CHECK(ents[0].bootable == 1);
        CHECK(ents[0].type == 0x0C);
        CHECK(ents[0].start_lba == 10);
        CHECK(ents[0].sector_count == 100);
        CHECK(ents[1].type == 0x83);
        CHECK(ents[1].start_lba == 120);
    }
}

static void test_gpt(void) {
    memset(disk, 0, sizeof disk);
    uint8_t *hdr = disk + 512;
    memcpy(hdr, "EFI PART", 8);
    wr32(hdr + 0x50, 4);
    wr32(hdr + 0x54, 128);
    wr64(hdr + 0x48, 2);

    uint8_t *ent = disk + 2 * 512;
    static const uint8_t linux_guid[16] = {
        0xAF,0x3D,0xC6,0x0F,0x83,0x84,0x72,0x47,
        0x8E,0x79,0x3D,0x69,0xD8,0x47,0x7D,0xE4
    };
    memcpy(ent, linux_guid, 16);
    wr64(ent + 0x20, 100);
    wr64(ent + 0x28, 999);

    uint8_t *ent2 = ent + 128;
    static const uint8_t efi_guid[16] = {
        0x28,0x73,0x2A,0xC1,0x1F,0xF8,0xD2,0x11,
        0xBA,0x4B,0x00,0xA0,0xC9,0x3E,0xC9,0x3B
    };
    memcpy(ent2, efi_guid, 16);
    wr64(ent2 + 0x20, 10);
    wr64(ent2 + 0x28, 50);

    block_device_t dev = { .sector_size = 512, .sector_shift = 9, .sector_count = 1024, .read = disk_read };
    gpt_entry_t ents[4];
    int n = gpt_parse(&dev, ents, 4);
    CHECK(n == 2);
    if (n == 2) {
        CHECK(gpt_is_linux(&ents[0]));
        CHECK(ents[0].start_lba == 100);
        CHECK(ents[0].end_lba == 999);
        CHECK(gpt_is_efi(&ents[1]));
        CHECK(ents[1].start_lba == 10);
    }
}

static void test_partition(void) {
    block_device_t parent = { .sector_size = 512, .sector_shift = 9, .sector_count = 1024, .read = disk_read };
    partition_t p;
    CHECK(partition_init(&p, &parent, 100, 500));
    CHECK(p.dev.sector_count == 500);
    CHECK(!partition_init(&p, &parent, 1000, 100));
    CHECK(!partition_init(&p, &parent, 100, 0));
}

int main(void) {
    test_string();
    test_mbr();
    test_gpt();
    test_partition();
    printf("sanitizer harness: %s (%d failures)\n", failures ? "FAILED" : "PASSED", failures);
    return failures ? 1 : 0;
}
