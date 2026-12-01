/* The mock models Google host-command wire bytes, not the driver's structs. */
#include <stdio.h>
#include <stdlib.h>
#include <stddef.h>
#define C_ASSERT(x) _Static_assert(x, #x)
#define FIELD_OFFSET(t,f) offsetof(t,f)
#define STATUS_INVALID_DEVICE_STATE (-10)
#define STATUS_INVALID_PARAMETER (-11)
#define REDRIX_EC_TEST
#include "../ec.c"

static UCHAR statusBytes[108], pdBytes[41], sop[252], cableBytes[252];
static ULONG features, chosen;
static unsigned commandsSent;
static unsigned cableReads;
static NTSTATUS statusReadResult;
#define CHECK(x) do { if (!(x)) { printf("ec test failure at %d\n", __LINE__); exit(1); } } while (0)

static NTSTATUS EcTransfer(WDFDEVICE d, ULONG cmd, ULONG version, const VOID *out,
                           ULONG nOut, VOID *in, ULONG nIn)
{
    const UCHAR *req = out;
    (void)d;
    CHECK(!version || cmd == 0x0101);
    if (cmd == 0x000d) {
        CHECK(!nOut && nIn == 8);
        memset(in, 0, 8);
        memcpy((UCHAR*)in + 4, &features, 4);
    } else if (cmd == 0x0133) {
        CHECK(nOut == 1 && !req[0] && nIn == 108);
        if (!NT_SUCCESS(statusReadResult)) return statusReadResult;
        memcpy(in, statusBytes, nIn);
    } else if (cmd == 0x0101) {
        ++cableReads;
        CHECK(version == 2 && nOut == 4 && !memcmp(out, "\0\0\0\0", 4) && nIn == 41);
        memcpy(in, pdBytes, nIn);
    } else if (cmd == 0x0131) {
        CHECK(nOut == 2 && req[0] == 0 && req[1] <= 1 && nIn == 252);
        memcpy(in, req[1] ? cableBytes : sop, nIn);
    } else if (cmd == 0x0132) {
        CHECK(nOut == 132 && !req[0] && req[1] == 2 && !req[2] && !req[3] && !nIn);
        chosen = req[4];
        for (unsigned i = 5; i < 132; ++i) CHECK(!req[i]);
        ++commandsSent;
    } else if (cmd == 0x011a || cmd == 0x0603) {
        CHECK(nOut == 1 && req[0] == 0 && nIn == (cmd == 0x011a ? 1u : 0u));
        if (in) *(UCHAR*)in = 0x1a;
        ++commandsSent;
    } else { CHECK(FALSE); }
    return STATUS_SUCCESS;
}

static void word(UCHAR *buf, unsigned pos, ULONG value) { memcpy(buf+pos, &value, 4); }
static void reset(void)
{
    memset(statusBytes, 0, sizeof(statusBytes));
    memset(sop, 0, sizeof(sop));
    memset(cableBytes, 0, sizeof(cableBytes));
    statusBytes[0] = statusBytes[1] = statusBytes[2] = statusBytes[5] = 1;
    statusBytes[11] = 1; statusBytes[49] = statusBytes[51] = 0x30;
    features = (1u<<9) | (1u<<10);
    chosen = 99; commandsSent = 0; sop[0] = 4;
    statusReadResult = STATUS_SUCCESS; cableReads = 0;
}
static void request(int expected)
{
    NTSTATUS s = RedrixEcRequestBestMode(NULL, 0);
    if (expected >= 0) CHECK(s == 0 && commandsSent == 1 && chosen == (ULONG)expected);
    else CHECK(s == expected && commandsSent == 0);
}

int main(void)
{
    REDRIX_EC_PORT p;
    reset();
    sop[1] = 1; word(sop,28,0x0001ff01); word(sop,32,1);
    request(0); /* USB-C display */

    reset();
    sop[1] = 1; word(sop,28,0x00018087); word(sop,32,1);
    cableBytes[0] = 4; word(cableBytes,4,3u<<27); word(cableBytes,16,2);
    request(1); /* TB3 device and passive Gen2 cable */
    commandsSent = 0; word(cableBytes,16,0);
    request(STATUS_NOT_SUPPORTED); /* USB2 cable */

    reset();
    word(sop,4,1u<<27); word(sop,16,1u<<27); /* USB4-capable hub */
    request(STATUS_DEVICE_NOT_READY); /* no SOP' result yet */
    cableBytes[0] = 4; word(cableBytes,4,3u<<27); word(cableBytes,16,3);
    request(2);
    commandsSent = 0; cableBytes[0] = 5; word(cableBytes,4,4u<<27);
    word(cableBytes,16,(3u<<21)|3); request(2); /* modern active USB4 cable */
    commandsSent = 0; word(cableBytes,20,1u<<8); request(STATUS_DEVICE_NOT_READY);

    reset(); features &= ~(1u<<10); request(STATUS_NOT_SUPPORTED);
    reset(); statusBytes[1] = 0; request(STATUS_RETRY); /* stale SOP while detaching */
    reset(); sop[1] = 9; request(STATUS_DEVICE_PROTOCOL_ERROR);

    reset();
    statusBytes[10] = 8; statusBytes[11] = 0x1a;
    CHECK(RedrixEcReadPort(NULL,0,&p) == 0 && p.DpPin == 8 && p.MuxFlags == 0x1a);
    CHECK(!commandsSent); /* observe alone preserves HPD IRQ */
    CHECK(!RedrixEcAckMux(NULL,0) && !RedrixEcConsumeHpdIrq(NULL,0) && commandsSent == 2);
    statusBytes[11] = 0x80;
    pdBytes[0] = 7; pdBytes[1] = 2; pdBytes[38] = 17; pdBytes[39] = 3; pdBytes[40] = 1;
    CHECK(!RedrixEcReadPort(NULL,0,&p) && p.ControlFlags == 17 && p.CableSpeed == 3 && p.CableGeneration == 1);
    pdBytes[2] = 1; CHECK(RedrixEcReadPort(NULL,0,&p) == STATUS_RETRY);

    reset();
    ULONG rawRoles = 0, rawConnection = 0;
    statusBytes[1] = statusBytes[2] = 0; statusBytes[5] = 2;
    statusBytes[6] = 1; statusBytes[8] = 1; statusBytes[10] = 8; statusBytes[11] = 0x24;
    CHECK(!RedrixEcReadPortDiagnostic(NULL,0,&p,&rawRoles,&rawConnection));
    CHECK(rawRoles == 0x01010002 && rawConnection == 0x24010000);
    CHECK(p.Enabled == 1 && !p.Role && !p.Polarity && !p.MuxFlags && !p.DpPin && !p.SopRevision);
    request(STATUS_INVALID_DEVICE_STATE); CHECK(!cableReads);
    statusBytes[11] = 0x80;
    CHECK(RedrixEcReadPort(NULL,0,&p) == STATUS_RETRY && !cableReads);
    statusBytes[1] = 1;
    request(STATUS_RETRY); CHECK(!cableReads);
    statusBytes[5] = 3;
    CHECK(RedrixEcReadPortDiagnostic(NULL,0,&p,&rawRoles,&rawConnection) == STATUS_DEVICE_PROTOCOL_ERROR);
    CHECK(rawRoles == 0x01010003 && rawConnection == 0x80010001);
    statusReadResult = STATUS_DEVICE_NOT_READY;
    CHECK(RedrixEcReadPortDiagnostic(NULL,0,&p,&rawRoles,&rawConnection) == STATUS_DEVICE_NOT_READY);
    CHECK(rawRoles == MAXULONG && rawConnection == MAXULONG);
    puts("EC wire format, DP/TBT/USB4 mode selection and IRQ rules passed.");
    return 0;
}
