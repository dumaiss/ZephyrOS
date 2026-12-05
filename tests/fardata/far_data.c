/* Mk2 test-owned DATA/blob, filesystem-to-view and whole-file outcomes. */
#include "kos.h"
#include "zones.h"

extern const unsigned char far_table[64];
extern unsigned char far_bss[256];
extern int far_data_far_sum(int a, int b) __banked;

static const char blob_expected[65] =
    "far-data blob payload 0123456789 ABCDEFGHIJKLMNOPQRSTUVWXYZ! xy\n";
static const char known_expected[65] =
    "KonaOS /system/known.bin: 64 bytes read into a mapped object..!\n";
static unsigned char work[512];
static unsigned int checks, failures;
static struct kview segment, object;

static void check(const char *label, int ok)
{
    ++checks;
    if (!ok) ++failures;
    printf("far-data: %s%s\r\n", label, ok ? " OK" : " FAIL");
}

static int same_bytes(const void *av, const void *bv, unsigned int count)
{
    const unsigned char *a = av, *b = bv;
    while (count-- != 0u) if (*a++ != *b++) return 0;
    return 1;
}

static int write_file(const char *path, unsigned int blocks)
{
    int file = open(path, KFS_O_WRITE | KFS_O_CREATE | KFS_O_TRUNC);
    unsigned int i, k;
    int status = 0;
    if (file < 0) return file;
    for (i = 0u; i < blocks; ++i) {
        for (k = 0u; k < sizeof(work); ++k) work[k] = (unsigned char)(k ^ i);
        if (write((unsigned int)file, work, sizeof(work)) != sizeof(work)) {
            status = -1;
            break;
        }
    }
    (void)close((unsigned int)file);
    return status;
}

int main(void)
{
    struct kos_seg_info info;
    unsigned int i, k, sum = 0u;
    int handle, payload, file, status, token;

    console_puts("far-data: begin\r\n");
    status = seginfo(SEG_LEVELS, &info);
    check("seginfo-kind", status == 0 && info.kind == KOS_SEG_KIND_DATA && info.zone == ZONE_LV);
    check("seginfo-size", info.size == 320u);
    status = xview(info.handle, 0ul, info.size, ZONE_LV, &segment);
    check("segment-view", status == 0 && vopen(&segment) == 0 && segment.ptr == (void *)0x4000u);
    for (i = 0u; i < 64u; ++i) sum += far_table[i];
    check("table-read", sum == 6540u);
    check("bss-zeroed", far_bss[0] == 0u && far_bss[255] == 0u);
    for (i = 0u; i < 256u; ++i) far_bss[i] = (unsigned char)(i ^ 0x5Au);
    for (i = 0u; i < 256u && far_bss[i] == (unsigned char)(i ^ 0x5Au); ++i) {}
    check("bss-write-read", i == 256u);
    check("segment-close", vclose(&segment) == 0);

    handle = xalloc(1024u, 0u);
    check("xalloc-object", handle >= 1);
    token = xview((unsigned int)handle, 0ul, 1024u, ZONE_IO, &object);
    check("object-view", token == 0 && vopen(&object) == 0);
    file = open("/fs/far_data.tmp", KFS_O_WRITE | KFS_O_CREATE | KFS_O_TRUNC);
    status = file >= 0 ? write((unsigned int)file, known_expected, 64u) : file;
    if (file >= 0) (void)close((unsigned int)file);
    check("card-write", status == 64);
    file = open("/fs/far_data.tmp", KFS_O_READ);
    status = file >= 0 ? read((unsigned int)file, object.ptr, 64u) : file;
    if (file >= 0) (void)close((unsigned int)file);
    check("read-into-view", status == 64);
    check("read-view-bytes", same_bytes(object.ptr, known_expected, 64u));
    file = open("/system/known.bin", KFS_O_READ);
    status = file >= 0 ? read((unsigned int)file, object.ptr, 64u) : file;
    if (file >= 0) (void)close((unsigned int)file);
    check("read-system", status == 64);
    check("read-system-bytes", same_bytes(object.ptr, known_expected, 64u));
    payload = blob(1u);
    check("blob-handle", payload >= 1);
    status = payload >= 1 ? xread((unsigned int)payload, 0ul, work, 64u) : -1;
    check("blob-read", status == 64);
    check("blob-bytes", same_bytes(work, blob_expected, 64u));
    status = vopen(&segment);
    check("segment-untouched", status == 0 && far_table[0] == 0xF0u &&
          far_bss[0] == 0x5Au && far_bss[255] == (unsigned char)(255u ^ 0x5Au));
    check("banked-copy", far_data_far_sum(far_table[0], far_table[1]) == 257);
    check("banked-view-intact", far_table[0] == 0xF0u && far_bss[255] == (unsigned char)(255u ^ 0x5Au));
    check("views-release", vclose(&segment) == 0 && vclose(&object) == 0 && vfree(&object) == 0);
    check("object-free", xfree((unsigned int)handle) == 0);

    handle = xload("/system/known.bin", 0u);
    check("xload-plain", handle >= 1);
    status = handle >= 1 ? xread((unsigned int)handle, 0ul, work, 64u) : -1;
    check("xload-plain-read", status == 64);
    check("xload-plain-bytes", same_bytes(work, known_expected, 64u));
    check("xload-plain-free", handle >= 1 && xfree((unsigned int)handle) == 0);
    check("xload-foreign-flags", xload("/system/known.bin", 1u) == -KOS_EINVAL);
    status = write_file("/fs/full.tmp", 32u);
    handle = status == 0 ? xload("/fs/full.tmp", 0u) : -1;
    check("xload-full", handle >= 1);
    status = 0;
    for (i = 0u; i < 32u && status == 0; ++i) {
        if (xread((unsigned int)handle, (unsigned long)i * 512ul, work, 512u) != 512) status = -1;
        for (k = 0u; k < 512u; ++k) if (work[k] != (unsigned char)(k ^ i)) status = -1;
    }
    check("xload-full-bytes", status == 0);
    check("xload-full-free", handle >= 1 && xfree((unsigned int)handle) == 0);
    check("big-write", write_file("/fs/big.tmp", 96u) == 0);
    check("xload-over-plain", xload("/fs/big.tmp", 0u) == -KOS_ENOSPC);
    handle = xalloc(4096u, 0u);
    check("xload-no-leak", handle >= 1);
    check("xload-no-leak-free", handle >= 1 && xfree((unsigned int)handle) == 0);
    (void)unlink("/fs/full.tmp");
    (void)unlink("/fs/big.tmp");
    (void)unlink("/fs/far_data.tmp");
    printf("far-data: %u checks, %u failures\r\n", checks, failures);
    console_puts(failures ? "far-data: FAIL\r\n" : "far-data: PASS\r\n");
    return failures ? 1 : 0;
}
