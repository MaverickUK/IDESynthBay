/* Packet commands to IDE Synth Bay's CD-ROM drive from Windows 95, through
   ASPI (WNASPI32.DLL, part of Windows 95). docs/windows-control.md. */
#pragma once
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

typedef struct {
    int ha, target;
    char revision[5];
} Drive;

typedef struct {
    int status;             /* 1: done, 4: error, 0: no answer in 10 s, -1: ASPI refused it */
    BYTE key, asc, ascq;    /* the drive's sense data, with an error */
} Result;

enum { ASPI_NONE = 0, ASPI_IN = 0x08, ASPI_OUT = 0x10 };

/* NULL if ASPI is there, else what's wrong. */
const char *aspi_open(void);
BOOL aspi_find(Drive *drive);
Result aspi_command(const Drive *drive, const BYTE cdb[12], int direction, void *data, DWORD bytes);

/* IDE Synth Bay's own command: function `f`, `bytes` of data. */
void bay_cdb(BYTE cdb[12], BYTE f, WORD bytes);
