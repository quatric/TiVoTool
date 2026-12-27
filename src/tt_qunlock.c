/* qunlock: unlock a capacity-locked Quantum drive, as fitted to early TiVos.
 *
 * The DOS tool qunlock.exe does this with raw port writes: select the drive, then
 *   sector count = 0x81, LBA low = 0xB5, LBA mid = 0x0E, LBA high = 0x9C, command = 0xF0
 * (a vendor specific ATA command, no data phase). The drive has to be power cycled afterwards to report its full size.
 * Here the same task file is sent through the operating system: SG_IO ATA PASS-THROUGH on Linux and
 * IOCTL_ATA_PASS_THROUGH on Windows. macOS offers no ATA pass-through. */
#include "tt.h"
#include "tt_os.h"

#include <ctype.h>
#include <stdio.h>
#include <string.h>

#define ATA_IDENTIFY 0xEC

#if defined(__linux__)
#include <errno.h>
#include <fcntl.h>
#include <scsi/sg.h>
#include <sys/ioctl.h>
#include <unistd.h>
#elif defined(_WIN32)
#include <ntddscsi.h>
#include <windows.h>
#endif

void tt_qunlock_taskfile(tt_ata_tf *tf)
{
    memset(tf, 0, sizeof *tf);
    tf->count = 0x81;
    tf->lbal = 0xB5;
    tf->lbam = 0x0E;
    tf->lbah = 0x9C;
    tf->device = 0xA0;
    tf->command = 0xF0;
}

/* IDENTIFY strings are stored with the two characters of each word swapped, padded with spaces. */
void tt_qunlock_identify_parse(const uint8_t id[512], char model[41], uint32_t *sectors)
{
    int n = 0;
    for (int i = 54; i < 94; i += 2) {
        model[n++] = (char)id[i + 1];
        model[n++] = (char)id[i];
    }
    while (n > 0 && (model[n - 1] == ' ' || !model[n - 1]))
        n--;
    model[n] = 0;
    for (int i = 0; i < n; i++)
        if (!isprint((unsigned char)model[i])) model[i] = '?';
    *sectors = (uint32_t)id[120] | (uint32_t)id[121] << 8 | (uint32_t)id[122] << 16 | (uint32_t)id[123] << 24;
}

int tt_qunlock_is_quantum(const char *model)
{
    for (; *model; model++) {
        const char *w = "QUANTUM";
        int i = 0;
        while (w[i] && toupper((unsigned char)model[i]) == w[i])
            i++;
        if (!w[i]) return 1;
    }
    return 0;
}

#if defined(__linux__)
/* 16 byte ATA PASS-THROUGH. in != NULL: one 512 byte PIO data-in sector, else no data. */
static int ata_send(const char *path, const tt_ata_tf *tf, uint8_t *in, char *err, size_t el)
{
    int fd = open(path, O_RDWR | O_NONBLOCK);
    if (fd < 0) {
        snprintf(err, el, "cannot open %s: %s", path, strerror(errno));
        return -1;
    }
    uint8_t cdb[16] = {0}, sense[32] = {0};
    cdb[0] = 0x85;
    cdb[1] = (uint8_t)((in ? 4 : 3) << 1); /* PIO data-in or non-data */
    cdb[2] = in ? 0x0E : 0x20;             /* data-in, length in sector count / ask for the registers back */
    cdb[4] = tf->features;
    cdb[6] = tf->count;
    cdb[8] = tf->lbal;
    cdb[10] = tf->lbam;
    cdb[12] = tf->lbah;
    cdb[13] = tf->device;
    cdb[14] = tf->command;
    sg_io_hdr_t h;
    memset(&h, 0, sizeof h);
    h.interface_id = 'S';
    h.cmdp = cdb;
    h.cmd_len = sizeof cdb;
    h.sbp = sense;
    h.mx_sb_len = sizeof sense;
    h.dxfer_direction = in ? SG_DXFER_FROM_DEV : SG_DXFER_NONE;
    h.dxferp = in;
    h.dxfer_len = in ? 512 : 0;
    h.timeout = 15000;
    int rc = ioctl(fd, SG_IO, &h);
    int saved = errno;
    close(fd);
    if (rc < 0) {
        snprintf(err, el, "ATA pass-through failed: %s", strerror(saved));
        return -1;
    }
    /* descriptor sense with the ATA return descriptor: status is at offset 21 */
    if (sense[0] == 0x72 && sense[8] == 0x09) {
        if (sense[21] & 0x01) {
            snprintf(err, el, "the drive rejected the command (status %02x, error %02x)", sense[21], sense[11]);
            return -1;
        }
    } else if (h.status || h.host_status || h.driver_status) {
        snprintf(err, el, "ATA pass-through failed (SCSI status %02x, host %02x, driver %02x)", h.status, h.host_status,
                 h.driver_status);
        return -1;
    }
    return 0;
}
#elif defined(_WIN32)
static int ata_send(const char *path, const tt_ata_tf *tf, uint8_t *in, char *err, size_t el)
{
    HANDLE f = CreateFileA(path, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING,
                           0, NULL);
    if (f == INVALID_HANDLE_VALUE) {
        snprintf(err, el, "cannot open %s (error %lu; run as administrator)", path, (unsigned long)GetLastError());
        return -1;
    }
    struct {
        ATA_PASS_THROUGH_EX a;
        uint8_t data[512];
    } r;
    memset(&r, 0, sizeof r);
    r.a.Length = sizeof r.a;
    r.a.AtaFlags = in ? ATA_FLAGS_DATA_IN : ATA_FLAGS_DRDY_REQUIRED;
    r.a.DataTransferLength = in ? 512 : 0;
    r.a.DataBufferOffset = in ? (ULONG_PTR)((uint8_t *)r.data - (uint8_t *)&r) : 0;
    r.a.TimeOutValue = 15;
    UCHAR *t = r.a.CurrentTaskFile;
    t[0] = tf->features;
    t[1] = tf->count;
    t[2] = tf->lbal;
    t[3] = tf->lbam;
    t[4] = tf->lbah;
    t[5] = tf->device;
    t[6] = tf->command;
    DWORD got = 0;
    BOOL ok = DeviceIoControl(f, IOCTL_ATA_PASS_THROUGH, &r, sizeof r, &r, sizeof r, &got, NULL);
    DWORD code = GetLastError();
    CloseHandle(f);
    if (!ok) {
        snprintf(err, el, "ATA pass-through failed (error %lu)", (unsigned long)code);
        return -1;
    }
    if (r.a.CurrentTaskFile[6] & 0x01) {
        snprintf(err, el, "the drive rejected the command (status %02x, error %02x)", r.a.CurrentTaskFile[6],
                 r.a.CurrentTaskFile[0]);
        return -1;
    }
    if (in) memcpy(in, r.data, 512);
    return 0;
}
#else
static int ata_send(const char *path, const tt_ata_tf *tf, uint8_t *in, char *err, size_t el)
{
    (void)path;
    (void)tf;
    (void)in;
    snprintf(err, el, "this system cannot send ATA commands to a drive; use Linux or Windows");
    return -1;
}
#endif

int tt_qunlock_identify(const char *drive, char model[41], uint32_t *sectors, char *err, size_t el)
{
    tt_ata_tf tf = {0};
    tf.count = 1;
    tf.device = 0xA0;
    tf.command = ATA_IDENTIFY;
    uint8_t id[512] = {0};
    if (ata_send(drive, &tf, id, err, el)) return -1;
    tt_qunlock_identify_parse(id, model, sectors);
    return 0;
}

int tt_qunlock_send(const char *drive, char *err, size_t el)
{
    tt_ata_tf tf;
    tt_qunlock_taskfile(&tf);
    return ata_send(drive, &tf, NULL, err, el);
}
