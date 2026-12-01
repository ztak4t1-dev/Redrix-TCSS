// SPDX-License-Identifier: MIT
#pragma once
#include <ntddk.h>
#include <wdf.h>
#include "ec.h"

typedef struct {
    UCHAR Usb2;
    UCHAR Usb3;
    CHAR Hsl;   // -1 follows the cable; 0 and 1 are firmware overrides.
    CHAR Sbu;
} REDRIX_PORT_CONFIG;

typedef struct {
    BOOLEAN HaveLink;
    BOOLEAN Flipped;
    BOOLEAN PendingIrq;
    UCHAR Pin;
} REDRIX_PMC_LINK;

typedef struct {
    WDFDEVICE Device;
    volatile ULONG *Registers;
    REDRIX_PMC_LINK Links[4];
} REDRIX_PMC;

// All calls are serialized by the device's passive-level callback. The PMC device
// owns the INTC1026 memory resource. Only the busy status register is read.
NTSTATUS RedrixPmcMap(REDRIX_PMC *pmc, WDFDEVICE device, WDFCMRESLIST translated);
VOID RedrixPmcResetCache(REDRIX_PMC *pmc);
VOID RedrixPmcUnmap(REDRIX_PMC *pmc);
BOOLEAN RedrixPmcBusy(const REDRIX_PMC *pmc);
// Use a fresh status from the corresponding INTC1079 IOM port for each call.
// STATUS_RETRY after an intermediate step requests a fresh EC/IOM snapshot.
NTSTATUS RedrixPmcUpdate(REDRIX_PMC *pmc, const REDRIX_PORT_CONFIG *config,
                         const REDRIX_EC_PORT *ec, ULONG iomStatus);
