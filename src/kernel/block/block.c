#include "block.h"
#include "drivers/ata/ata.h"

static uint32_t shift_for(uint32_t size) {
    uint32_t s = 0;
    while (s < 31 && ((uint32_t)1 << s) < size) s++;
    return s;
}

bool block_valid(const block_device_t *dev, uint64_t lba, uint32_t count) {
    if (!dev || !dev->read || dev->sector_size == 0) return false;
    if (count == 0) return false;
    if (lba >= dev->sector_count) return false;
    if ((uint64_t)count > dev->sector_count - lba) return false;
    return true;
}

static bool part_range_ok(const partition_t *p, uint64_t lba, uint32_t count) {
    if (!p || !p->parent || count == 0) return false;
    if (lba >= p->dev.sector_count) return false;
    if (p->start > UINT64_MAX - lba) return false;
    return (uint64_t)count <= p->dev.sector_count - lba;
}

bool block_read(block_device_t *dev, uint64_t lba, uint32_t count, void *buf) {
    if (!block_valid(dev, lba, count)) return false;
    return dev->read(dev->ctx, lba, count, buf);
}

bool block_write(block_device_t *dev, uint64_t lba, uint32_t count, const void *buf) {
    if (!dev) return false;
    if (dev->read_only) return false;
    if (!dev->write) return false;
    if (!block_valid(dev, lba, count)) return false;
    return dev->write(dev->ctx, lba, count, buf);
}

bool block_flush(block_device_t *dev) {
    if (!dev) return true;
    if (dev->read_only || !dev->flush) return true;
    return dev->flush(dev->ctx);
}

static bool ata_read(void *ctx, uint64_t lba, uint32_t count, void *buf) {
    int drive = (int)(intptr_t)ctx;
    uint32_t done = 0;
    uint8_t *p = (uint8_t *)buf;

    if (lba > ATA_MAX_LBA28 || (uint64_t)count > ATA_MAX_LBA28 - lba) return false;

    while (done < count) {
        uint32_t n = count - done;
        if (n > ATA_MAX_CHUNK) n = ATA_MAX_CHUNK;
        if (!ata_read_sectors(drive, (uint32_t)(lba + done), (uint16_t)n, p + (uint32_t)done * ATA_SECTOR_SIZE)) return false;
        done += n;
    }
    return true;
}

static bool ata_write(void *ctx, uint64_t lba, uint32_t count, const void *buf) {
    int drive = (int)(intptr_t)ctx;
    uint32_t done = 0;
    const uint8_t *p = (const uint8_t *)buf;

    if (lba > ATA_MAX_LBA28 || (uint64_t)count > ATA_MAX_LBA28 - lba) return false;

    while (done < count) {
        uint32_t n = count - done;
        if (n > ATA_MAX_CHUNK) n = ATA_MAX_CHUNK;
        if (!ata_write_sectors(drive, (uint32_t)(lba + done), (uint16_t)n, p + (uint32_t)done * ATA_SECTOR_SIZE)) return false;
        done += n;
    }
    return true;
}

static bool ata_flush(void *ctx) {
    return ata_flush_sectors((int)(intptr_t)ctx);
}

bool block_bind_ata(block_device_t *out, int drive) {
    ata_drive_t *d = ata_get_drive(drive);
    if (!out || !d || !d->present || d->atapi) return false;

    out->sector_size = ATA_SECTOR_SIZE;
    out->sector_shift = shift_for(ATA_SECTOR_SIZE);
    out->sector_count = d->sectors;
    out->read_only = false;
    out->ctx = (void *)(intptr_t)drive;
    out->read = ata_read;
    out->write = ata_write;
    out->flush = ata_flush;
    return true;
}

static bool part_read(void *ctx, uint64_t lba, uint32_t count, void *buf) {
    partition_t *p = (partition_t *)ctx;
    if (!part_range_ok(p, lba, count)) return false;
    return block_read(p->parent, p->start + lba, count, buf);
}

static bool part_write(void *ctx, uint64_t lba, uint32_t count, const void *buf) {
    partition_t *p = (partition_t *)ctx;
    if (!part_range_ok(p, lba, count)) return false;
    return block_write(p->parent, p->start + lba, count, buf);
}

static bool part_flush(void *ctx) {
    partition_t *p = (partition_t *)ctx;
    return block_flush(p->parent);
}

bool partition_init(partition_t *part, block_device_t *parent, uint64_t start_lba, uint64_t sector_count) {
    if (!part || !parent || !parent->read) return false;
    if (start_lba > parent->sector_count) return false;
    if (sector_count == 0 || sector_count > parent->sector_count - start_lba) return false;

    part->parent = parent;
    part->start = start_lba;
    part->dev.sector_size = parent->sector_size;
    part->dev.sector_shift = parent->sector_shift;
    part->dev.sector_count = sector_count;
    part->dev.read_only = parent->read_only;
    part->dev.ctx = part;
    part->dev.read = part_read;
    part->dev.write = parent->write ? part_write : NULL;
    part->dev.flush = parent->flush ? part_flush : NULL;
    return true;
}

bool mbr_is_fat(uint8_t type) {
    switch (type) {
        case 0x01:
        case 0x04:
        case 0x06:
        case 0x0B:
        case 0x0C:
        case 0x0E:
        case 0x11:
        case 0x14:
        case 0x16:
        case 0x1B:
        case 0x1C:
            return true;
        default:
            return false;
    }
}

static uint32_t rd32le(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static uint64_t rd64le(const uint8_t *p) {
    return (uint64_t)rd32le(p) | ((uint64_t)rd32le(p + 4) << 32);
}

static const uint8_t GPT_GUID_LINUX[16] = {
    0xAF, 0x3D, 0xC6, 0x0F, 0x83, 0x84, 0x72, 0x47,
    0x8E, 0x79, 0x3D, 0x69, 0xD8, 0x47, 0x7D, 0xE4
};

static const uint8_t GPT_GUID_EFI[16] = {
    0x28, 0x73, 0x2A, 0xC1, 0x1F, 0xF8, 0xD2, 0x11,
    0xBA, 0x4B, 0x00, 0xA0, 0xC9, 0x3E, 0xC9, 0x3B
};

static bool guid_eq(const uint8_t *a, const uint8_t *b) {
    for (int i = 0; i < 16; i++) if (a[i] != b[i]) return false;
    return true;
}

static bool guid_is_zero(const uint8_t *a) {
    for (int i = 0; i < 16; i++) if (a[i]) return false;
    return true;
}

int gpt_parse(block_device_t *dev, gpt_entry_t *out, int max) {
    if (!dev || !out || max <= 0) return 0;
    if (dev->sector_size < 512) return 0;

    uint8_t hdr[512];
    if (!block_read(dev, 1, 1, hdr)) return 0;
    if (hdr[0] != 'E' || hdr[1] != 'F' || hdr[2] != 'I' ||
        hdr[3] != ' ' || hdr[4] != 'P' || hdr[5] != 'A' ||
        hdr[6] != 'R' || hdr[7] != 'T') return 0;

    uint32_t entry_size = rd32le(hdr + 0x54);
    uint32_t entry_count = rd32le(hdr + 0x50);
    uint64_t entries_lba = rd64le(hdr + 0x48);
    if (entry_size < 128 || entry_size > 4096) return 0;
    if (entry_count == 0 || entry_count > 1024) return 0;
    if (entries_lba == 0 || entries_lba >= dev->sector_count) return 0;

    uint32_t per_sector = dev->sector_size / entry_size;
    if (per_sector == 0) return 0;

    uint8_t sec[4096];
    uint32_t sector_bytes = dev->sector_size;
    if (sector_bytes > sizeof sec) sector_bytes = sizeof sec;

    int found = 0;
    uint32_t idx = 0;
    while (idx < entry_count && found < max) {
        uint64_t lba = entries_lba + idx / per_sector;
        if (!block_read(dev, lba, 1, sec)) break;
        uint32_t within = idx % per_sector;
        for (uint32_t k = within; k < per_sector && idx < entry_count && found < max; k++, idx++) {
            const uint8_t *e = sec + k * entry_size;
            if (guid_is_zero(e)) continue;
            uint64_t start = rd64le(e + 0x20);
            uint64_t end = rd64le(e + 0x28);
            if (end < start) continue;
            if (start >= dev->sector_count) continue;
            if (end >= dev->sector_count) end = dev->sector_count - 1;
            for (int i = 0; i < 16; i++) out[found].type_guid[i] = e[i];
            out[found].start_lba = start;
            out[found].end_lba = end;
            found++;
        }
    }
    return found;
}

bool gpt_is_linux(const gpt_entry_t *e) {
    return e && guid_eq(e->type_guid, GPT_GUID_LINUX);
}

bool gpt_is_efi(const gpt_entry_t *e) {
    return e && guid_eq(e->type_guid, GPT_GUID_EFI);
}

int mbr_parse(block_device_t *dev, mbr_entry_t *out, int max) {
    if (!dev || !out || max <= 0) return 0;
    if (dev->sector_size < 512) return 0;

    uint8_t sec[512];
    if (!block_read(dev, 0, 1, sec)) return 0;
    if (sec[510] != 0x55 || sec[511] != 0xAA) return 0;

    int found = 0;
    for (int i = 0; i < 4 && found < max; i++) {
        const uint8_t *e = sec + 446 + i * 16;

        uint8_t type = e[4];
        if (type == 0x00 || type == 0xEE) continue;

        uint32_t start = (uint32_t)e[8] | ((uint32_t)e[9] << 8) |
                         ((uint32_t)e[10] << 16) | ((uint32_t)e[11] << 24);
        uint32_t count = (uint32_t)e[12] | ((uint32_t)e[13] << 8) |
                         ((uint32_t)e[14] << 16) | ((uint32_t)e[15] << 24);

        if (count == 0) continue;
        if ((uint64_t)start >= dev->sector_count) continue;
        if ((uint64_t)count > dev->sector_count - start) continue;

        out[found].bootable = (e[0] == 0x80) ? 1 : 0;
        out[found].type = type;
        out[found].start_lba = start;
        out[found].sector_count = count;
        found++;
    }
    return found;
}
