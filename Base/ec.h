/* Fixed-function client of the Chromebook EC bus. All calls require PASSIVE_LEVEL. */
#pragma once
#include <ntddk.h>
#include <wdf.h>

typedef struct {
    UCHAR MuxFlags, DpPin, Enabled, Role, Polarity;
    UCHAR CableSpeed, CableGeneration, ControlFlags;
    USHORT SopRevision, CableRevision;
} REDRIX_EC_PORT, *PREDRIX_EC_PORT;

typedef struct {
    BOOLEAN RequireApModeEntry, RequireMuxAck;
} REDRIX_EC_CAP, *PREDRIX_EC_CAP;

NTSTATUS RedrixEcPortCount(WDFDEVICE device, PUCHAR count);
NTSTATUS RedrixEcReadCapabilities(WDFDEVICE device, PREDRIX_EC_CAP caps);
/* DpPin is a bitmask (bit 0 = A). Enabled/Role use USB_PD_CONTROL encoding. */
NTSTATUS RedrixEcReadPort(WDFDEVICE device, UCHAR port, PREDRIX_EC_PORT state);
/* Optional raw words are MAXULONG before a successful TYPEC_STATUS transfer.
 * Low to high bytes: data/power/VCONN/polarity and connected/SOP/PD enabled/mux. */
NTSTATUS RedrixEcReadPortDiagnostic(WDFDEVICE device, UCHAR port, PREDRIX_EC_PORT state,
                                    ULONG *rawRoles, ULONG *rawConnection);
/* Only for a fresh attach without an active alt mode; caller rate-limits retries. */
NTSTATUS RedrixEcRequestBestMode(WDFDEVICE device, UCHAR port);
NTSTATUS RedrixEcConsumeHpdIrq(WDFDEVICE device, UCHAR port);
/* Caller must have applied the exact mux state successfully before this call. */
NTSTATUS RedrixEcAckMux(WDFDEVICE device, UCHAR port);
