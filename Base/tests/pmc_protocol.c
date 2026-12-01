// Compile with tests/include on the include path. No WDF, MMIO or EC operations.
#include <stdio.h>
#include <stdlib.h>
#define REDRIX_PMC_PROTOCOL_TEST 1
#include "../pmc.c"

static unsigned count;
static UCHAR bytes[8], length;
static NTSTATUS sendResult;

static NTSTATUS Send(REDRIX_PMC *pmc, const UCHAR *message, UCHAR n)
{
    (void)pmc;
    if (n > sizeof(bytes) || count++) abort();
    memcpy(bytes, message, n);
    length = n;
    return sendResult;
}

static void step(int line, REDRIX_PMC *pmc, REDRIX_PORT_CONFIG *cfg,
                 REDRIX_EC_PORT *ec, ULONG iom, NTSTATUS expected,
                 const UCHAR *packet, UCHAR n)
{
    count = length = 0;
    NTSTATUS actual = RedrixPmcUpdate(pmc, cfg, ec, iom);
    if (actual != expected || count != (unsigned)(n != 0) || length != n ||
        (n && memcmp(bytes, packet, n) != 0)) {
        fprintf(stderr, "Line %d: result %ld/%ld, messages %u, length %u/%u\n",
                line, (long)actual, (long)expected, count, length, n);
        exit(1);
    }
}

// Expected byte strings are Intel TCSS wire fields, independent from the
// production constants. In particular DP pin D has EC bitmask 8, IPC ordinal 4.
#define STEP(i,s,packet) step(__LINE__, &pmc, &cfg, &ec, i, s, (const UCHAR *)packet, (UCHAR)(sizeof(packet)-1))

int main(void)
{
    ULONG dummy = 0;
    REDRIX_PMC pmc = {0};
    REDRIX_PORT_CONFIG cfg = {3, 3, -1, -1};
    REDRIX_EC_PORT ec = {0};
    const ULONG usb = 0x800000c0, safe = 0x80000100, dp = 0x80000180;
    const ULONG dpHpd = dp | 0x1000;
    pmc.Registers = &dummy;
    ec.Enabled = 2;
    ec.Role = 2;
    ec.MuxFlags = 0x1f; // USB + DP, flipped cable, HPD IRQ + level.
    ec.DpPin = 8;
    STEP(0, STATUS_RETRY, "\x30\x63");
    ec.MuxFlags &= ~8u; // EC read consumed the IRQ; driver must deliver later.
    STEP(usb, STATUS_RETRY, "\x32");
    STEP(safe, STATUS_RETRY, "\x33\x10\0\0\x02\x04\0\0");
    STEP(dp, STATUS_RETRY, "\x34\x10");
    STEP(dpHpd, STATUS_SUCCESS, "\x34\x30");
    STEP(dpHpd, STATUS_SUCCESS, "");
    ec.Enabled = ec.MuxFlags = 0;
    STEP(dpHpd, STATUS_RETRY, "\x34\0");
    STEP(dp, STATUS_RETRY, "\x31\x03");
    STEP(0, STATUS_SUCCESS, "");

    ec.Enabled = ec.Role = 2;
    ec.MuxFlags = 0x40; // TBT3 passive, cable speed 2, generation 1
    ec.CableSpeed = 2;
    ec.CableGeneration = 1;
    STEP(usb, STATUS_RETRY, "\x32");
    STEP(safe, STATUS_RETRY, "\x33\x20\0\0\0\0\0\x14");
    STEP(0x800001c0, STATUS_SUCCESS, "");
    ec.MuxFlags = 0x80; // USB4 passive, speed 2 + force LSR
    STEP(safe, STATUS_RETRY, "\x33\x20\0\0\0\0\x80\x04");
    ec.CableSpeed = 0;
    STEP(safe, STATUS_NOT_SUPPORTED, "");
    ec.MuxFlags = 2;
    ec.DpPin = 12; // ambiguous C/D negotiation
    STEP(0, STATUS_NOT_SUPPORTED, "");
    ec.DpPin = 4;
    ec.MuxFlags = 0xc2;
    STEP(0, STATUS_DEVICE_PROTOCOL_ERROR, "");
    ec.MuxFlags = 1;
    cfg.Usb2 = cfg.Usb3 = 1;
    ec.Role = 0; // device data role
    STEP(0, STATUS_RETRY, "\x10\x11");
    STEP(usb | 0x400, STATUS_SUCCESS, "");
    STEP(0xffffffff, STATUS_DEVICE_NOT_READY, "");
    sendResult = STATUS_IO_DEVICE_ERROR;
    STEP(0, STATUS_IO_DEVICE_ERROR, "\x10\x11");
    puts("PMC protocol smoke tests passed.");
    return 0;
}
