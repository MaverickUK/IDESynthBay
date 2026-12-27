#include "aspi.h"

#pragma pack(push, 1)
typedef struct {
    BYTE cmd, status, ha, flags;
    DWORD reserved;
    BYTE target, lun, type;
} GetType;
typedef struct {
    BYTE cmd;
    volatile BYTE status;
    BYTE ha, flags;
    DWORD reserved;
    BYTE target, lun;
    WORD reserved1;
    DWORD bytes;
    BYTE *data;
    BYTE sense_bytes, cdb_bytes, ha_status, target_status;
    void *post, *reserved2;
    BYTE reserved3[16];
    BYTE cdb[16];
    BYTE sense[16];
} Exec;
#pragma pack(pop)

static DWORD(__cdecl *support)(void);
static DWORD(__cdecl *submit)(void *);

/* No C runtime, but the compiler may still call these. */
void *memset(void *d, int v, size_t n) {
    volatile BYTE *p = d;
    while (n--) *p++ = (BYTE)v;
    return d;
}
void *memcpy(void *d, const void *s, size_t n) {
    volatile BYTE *p = d;
    const BYTE *q = s;
    while (n--) *p++ = *q++;
    return d;
}

const char *aspi_open(void) {
    HMODULE dll = LoadLibraryA("WNASPI32.DLL");
    if (!dll) return "WNASPI32.DLL isn't on this PC.";
    support = (DWORD(__cdecl *)(void))(void *)GetProcAddress(dll, "GetASPI32SupportInfo");
    submit = (DWORD(__cdecl *)(void *))(void *)GetProcAddress(dll, "SendASPI32Command");
    if (!support || !submit) return "WNASPI32.DLL isn't one this program knows.";
    DWORD s = support();
    if (((s >> 8) & 0xFF) != 1) return "ASPI didn't start. Is the CD-ROM drive using MS-DOS compatibility mode?";
    if (!(s & 0xFF)) return "ASPI found no drives.";
    return NULL;
}

Result aspi_command(const Drive *drive, const BYTE cdb[12], int direction, void *data, DWORD bytes) {
    static Exec x; /* static: ASPI may still hold it after a time-out */
    Result r = {0, 0, 0, 0};
    memset(&x, 0, sizeof x);
    x.cmd = 2; /* execute a SCSI command */
    x.ha = (BYTE)drive->ha;
    x.target = (BYTE)drive->target;
    x.flags = (BYTE)direction;
    x.bytes = bytes;
    x.data = data;
    x.sense_bytes = 14;
    x.cdb_bytes = 12;
    memcpy(x.cdb, cdb, 12);
    submit(&x);
    for (int i = 0; x.status == 0 && i < 10000; i += 5) Sleep(5);
    r.status = x.status == 0 ? 0 : x.status == 1 ? 1 : x.status == 4 ? 4 : -1;
    r.key = x.sense[2] & 0x0F;
    r.asc = x.sense[12];
    r.ascq = x.sense[13];
    return r;
}

BOOL aspi_find(Drive *drive) {
    int adapters = support() & 0xFF;
    for (int ha = 0; ha < adapters; ++ha)
        for (int target = 0; target < 8; ++target) {
            GetType t;
            memset(&t, 0, sizeof t);
            t.cmd = 1; /* get device type */
            t.ha = (BYTE)ha;
            t.target = (BYTE)target;
            submit(&t);
            if (t.status != 1 || t.type != 5) continue; /* a CD-ROM drive */
            static BYTE inquiry[36];
            static const BYTE cdb[12] = {0x12, 0, 0, 0, 36};
            Drive d = {ha, target, ""};
            memset(inquiry, 0, sizeof inquiry);
            if (aspi_command(&d, cdb, ASPI_IN, inquiry, sizeof inquiry).status != 1) continue;
            static const char name[] = "IDESynthBay CD-ROM";
            int i = 0;
            while (name[i] && inquiry[8 + i] == (BYTE)name[i]) ++i;
            if (name[i]) continue;
            memcpy(d.revision, inquiry + 32, 4);
            *drive = d;
            return TRUE;
        }
    return FALSE;
}

void bay_cdb(BYTE cdb[12], BYTE f, WORD bytes) {
    memset(cdb, 0, 12);
    cdb[0] = 0xD0;
    cdb[1] = 'I';
    cdb[2] = 'S';
    cdb[3] = 'B';
    cdb[4] = f;
    cdb[7] = (BYTE)(bytes >> 8);
    cdb[8] = (BYTE)bytes;
}
