/* ISBPROBE: does Windows 95 pass commands, and data both ways, to IDE Synth
   Bay's CD-ROM drive unchanged? Shows one message box. Changes nothing for good:
   the CD volume is moved and put back. */
#include "aspi.h"

static char report[2000];
static int passed = 1;

static void line(const char *what, BOOL ok, const Result *r) {
    char s[160];
    if (ok)
        wsprintfA(s, "%s: OK\n", what);
    else
        wsprintfA(s, "%s: FAILED (status %d, sense %X/%02X/%02X)\n", what, r->status, r->key, r->asc, r->ascq);
    if (!ok) passed = 0;
    lstrcatA(report, s);
}

static BOOL volume(const Drive *d, BYTE page[24], Result *r) {
    static const BYTE sense[12] = {0x5A, 0, 0x0E, 0, 0, 0, 0, 0, 24};
    *r = aspi_command(d, sense, ASPI_IN, page, 24);
    return r->status == 1 && (page[8] & 0x3F) == 0x0E;
}

static BOOL set_volume(const Drive *d, const BYTE page[24], Result *r) {
    static const BYTE select[12] = {0x55, 0x10, 0, 0, 0, 0, 0, 0, 24};
    static BYTE copy[24];
    memcpy(copy, page, 24);
    copy[0] = copy[1] = 0; /* the length is reserved in MODE SELECT */
    *r = aspi_command(d, select, ASPI_OUT, copy, 24);
    return r->status == 1;
}

static void run(void) {
    static BYTE before[24], now[24], hello[32], pattern[64];
    BYTE cdb[12];
    Drive d;
    Result r = {0, 0, 0, 0};
    const char *problem = aspi_open();
    if (problem || !aspi_find(&d)) {
        lstrcpyA(report, problem ? problem : "ASPI is there, but no IDE Synth Bay CD-ROM drive was found.");
        passed = 0;
        return;
    }
    wsprintfA(report, "Found the drive: adapter %d, unit %d\n\n", d.ha, d.target);

    line("Read the CD volume", volume(&d, before, &r), &r);
    memcpy(now, before, 24);
    now[17] = 101; /* left */
    now[19] = 77;  /* right */
    line("Set the CD volume", set_volume(&d, now, &r), &r);
    memset(now, 0, 24);
    line("Read it back", volume(&d, now, &r) && now[17] == 101 && now[19] == 77, &r);
    line("Put it back", set_volume(&d, before, &r), &r);

    bay_cdb(cdb, 0, sizeof hello); /* hello */
    r = aspi_command(&d, cdb, ASPI_IN, hello, sizeof hello);
    BOOL ok = r.status == 1 && hello[0] == 'I' && hello[1] == 'S' && hello[2] == 'B' && hello[3] == 1;
    line("Our own command, data from the drive", ok, &r);
    for (int i = 0; i < 64; ++i) pattern[i] = (BYTE)(i * 7 + 3);
    bay_cdb(cdb, 1, sizeof pattern); /* check a known pattern */
    r = aspi_command(&d, cdb, ASPI_OUT, pattern, sizeof pattern);
    line("Our own command, data to the drive", r.status == 1, &r);
    pattern[63] ^= 1;
    r = aspi_command(&d, cdb, ASPI_OUT, pattern, sizeof pattern);
    line("A wrong byte is noticed", r.status == 4 && r.key == 5 && r.asc == 0x26, &r);
    if (ok) {
        hello[31] = 0;
        lstrcatA(report, "\nFirmware ");
        lstrcatA(report, (const char *)hello + 8);
        lstrcatA(report, "\n");
    }
}

void __stdcall start(void) {
    run();
    lstrcatA(report, passed ? "\nEverything works." : "\nSomething didn't work.");
    MessageBoxA(NULL, report, "IDE Synth Bay test", MB_OK | (passed ? MB_ICONINFORMATION : MB_ICONEXCLAMATION));
    ExitProcess(0);
}
