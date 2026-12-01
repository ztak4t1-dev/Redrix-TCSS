// SPDX-License-Identifier: MIT
// REDRIX (Alder Lake) only. Wire format follows Intel's intel_pmc_mux.c;
// firmware transport is the seven-argument serialized coreboot PMC.IPCS method.
#include "pmc.h"
#ifndef REDRIX_PMC_PROTOCOL_TEST
#include <acpiioct.h>
#endif

#define PMC_STATUS_MAP_SIZE 8
#define PMC_IPCS_TIMEOUT_MS 3000
#define PMC_USB_COMMAND 0xa7

enum { Connect, Disconnect, Safe, Alternate, Hpd };
enum { ActivityUsb = 3, ActivitySafe = 4, ActivityDp = 5, ActivityDpUsb = 6,
       ActivityTbt = 7, ActivityAltUsb = 12, ActivityAltTbtUsb = 13 };

#ifdef REDRIX_PMC_PROTOCOL_TEST
static NTSTATUS Send(REDRIX_PMC *pmc, const UCHAR *message, UCHAR length);
#else
NTSTATUS RedrixPmcMap(REDRIX_PMC *pmc, WDFDEVICE device, WDFCMRESLIST translated)
{
    PCM_PARTIAL_RESOURCE_DESCRIPTOR candidate = NULL;
    if (pmc->Registers != NULL) return STATUS_INVALID_DEVICE_STATE;
    for (ULONG i = 0; i < WdfCmResourceListGetCount(translated); ++i) {
        PCM_PARTIAL_RESOURCE_DESCRIPTOR r = WdfCmResourceListGetDescriptor(translated, i);
        if (r == NULL || r->Type != CmResourceTypeMemory) continue;
        if (candidate != NULL || r->u.Memory.Length < PMC_STATUS_MAP_SIZE ||
            (r->u.Memory.Start.QuadPart & 3) != 0)
            return STATUS_DEVICE_CONFIGURATION_ERROR;
        candidate = r;
    }
    if (!candidate) return STATUS_RESOURCE_TYPE_NOT_FOUND;
    pmc->Registers = (volatile ULONG *)MmMapIoSpaceEx(candidate->u.Memory.Start,
        PMC_STATUS_MAP_SIZE, PAGE_READONLY | PAGE_NOCACHE);
    if (!pmc->Registers) return STATUS_INSUFFICIENT_RESOURCES;
    pmc->Device = device;
    RedrixPmcResetCache(pmc);
    return STATUS_SUCCESS;
}

VOID RedrixPmcResetCache(REDRIX_PMC *pmc)
{
    RtlZeroMemory(pmc->Links, sizeof(pmc->Links));
}

VOID RedrixPmcUnmap(REDRIX_PMC *pmc)
{
    if (pmc->Registers) MmUnmapIoSpace((PVOID)pmc->Registers, PMC_STATUS_MAP_SIZE);
    RtlZeroMemory(pmc, sizeof(*pmc));
}

BOOLEAN RedrixPmcBusy(const REDRIX_PMC *pmc)
{
    return !pmc->Registers || (READ_REGISTER_ULONG(pmc->Registers + 1) & 1) != 0;
}

// No raw command path is exported. Only the mux operations in this file can
// fill the seven arguments. The two unused firmware write-buffer words are zero.
static NTSTATUS Send(REDRIX_PMC *pmc, const UCHAR *message, UCHAR length)
{
    ULONG inputWords[32] = {0}, outputWords[32] = {0};
    PACPI_EVAL_INPUT_BUFFER_COMPLEX input = (PVOID)inputWords;
    PACPI_EVAL_OUTPUT_BUFFER output = (PVOID)outputWords;
    PACPI_METHOD_ARGUMENT arg;
    ULONG params[7] = {PMC_USB_COMMAND, 0, length, 0, 0, 0, 0};
    ULONG values[5] = {0};
    ULONG_PTR returned = 0;
    WDF_MEMORY_DESCRIPTOR inDesc, outDesc;
    WDF_REQUEST_SEND_OPTIONS options;
    NTSTATUS status;
    if (length != 1 && length != 2 && length != 8) return STATUS_INVALID_PARAMETER;
    if (RedrixPmcBusy(pmc)) return STATUS_DEVICE_BUSY;
    RtlCopyMemory(params + 3, message, length);
    input->Signature = ACPI_EVAL_INPUT_BUFFER_COMPLEX_SIGNATURE;
    RtlCopyMemory(input->MethodName, "IPCS", 4);
    input->Size = RTL_NUMBER_OF(params) * ACPI_METHOD_ARGUMENT_LENGTH(sizeof(ULONG));
    input->ArgumentCount = RTL_NUMBER_OF(params);
    arg = input->Argument;
    for (ULONG i = 0; i < RTL_NUMBER_OF(params); ++i) {
        ACPI_METHOD_SET_ARGUMENT_INTEGER(arg, params[i]);
        arg = ACPI_METHOD_NEXT_ARGUMENT(arg);
    }
    WDF_MEMORY_DESCRIPTOR_INIT_BUFFER(&inDesc, input,
        FIELD_OFFSET(ACPI_EVAL_INPUT_BUFFER_COMPLEX, Argument) + input->Size);
    WDF_MEMORY_DESCRIPTOR_INIT_BUFFER(&outDesc, output, sizeof(outputWords));
    WDF_REQUEST_SEND_OPTIONS_INIT(&options, WDF_REQUEST_SEND_OPTION_TIMEOUT);
    WDF_REQUEST_SEND_OPTIONS_SET_TIMEOUT(&options, WDF_REL_TIMEOUT_IN_MS(PMC_IPCS_TIMEOUT_MS));
    status = WdfIoTargetSendIoctlSynchronously(WdfDeviceGetIoTarget(pmc->Device), NULL,
        IOCTL_ACPI_EVAL_METHOD, &inDesc, &outDesc, &options, &returned);
    if (!NT_SUCCESS(status)) return status;
    if (returned < (ULONG_PTR)FIELD_OFFSET(ACPI_EVAL_OUTPUT_BUFFER, Argument) ||
        returned > sizeof(outputWords) || output->Length > returned ||
        output->Length < (ULONG)FIELD_OFFSET(ACPI_EVAL_OUTPUT_BUFFER, Argument) ||
        output->Signature != ACPI_EVAL_OUTPUT_BUFFER_SIGNATURE ||
        output->Count != RTL_NUMBER_OF(values)) return STATUS_ACPI_INVALID_DATA;
    SIZE_T offset = FIELD_OFFSET(ACPI_EVAL_OUTPUT_BUFFER, Argument);
    for (ULONG i = 0; i < RTL_NUMBER_OF(values); ++i) {
        if (output->Length - offset < (SIZE_T)FIELD_OFFSET(ACPI_METHOD_ARGUMENT, Data))
            return STATUS_ACPI_INVALID_DATA;
        arg = (PACPI_METHOD_ARGUMENT)((PUCHAR)output + offset);
        if (arg->Type != ACPI_METHOD_ARGUMENT_INTEGER ||
            (arg->DataLength != sizeof(ULONG) && arg->DataLength != sizeof(ULONGLONG)) ||
            ACPI_METHOD_ARGUMENT_LENGTH(arg->DataLength) > output->Length - offset)
            return STATUS_ACPI_INVALID_DATA;
        values[i] = arg->Argument;
        offset += ACPI_METHOD_ARGUMENT_LENGTH(arg->DataLength);
    }
    if (values[0] == 2) return STATUS_IO_TIMEOUT;
    if (values[0] != 0) return STATUS_IO_DEVICE_ERROR;
    ULONG response = values[1] >> ((message[0] & 15) <= Disconnect ? 16 : 8);
    if ((response & 1) == 0) return STATUS_SUCCESS;
    return (response & 2) ? STATUS_IO_DEVICE_ERROR : STATUS_DEVICE_BUSY;
}
#endif

static NTSTATUS SendShort(REDRIX_PMC *pmc, const REDRIX_PORT_CONFIG *p,
                          UCHAR usage, UCHAR byte1)
{
    UCHAR message[] = {(UCHAR)((p->Usb3 << 4) | usage), byte1};
    return Send(pmc, message, usage == Safe ? 1 : 2);
}

static NTSTATUS SendAlt(REDRIX_PMC *pmc, const REDRIX_PORT_CONFIG *p, UCHAR kind, ULONG data)
{
    UCHAR message[8] = {(UCHAR)((p->Usb3 << 4) | Alternate), (UCHAR)(kind << 4), 0, 0};
    RtlCopyMemory(&message[4], &data, sizeof(data));
    return Send(pmc, message, sizeof(message));
}

// All calls must observe actual status again on the next poll after a transition.
static NTSTATUS Transition(NTSTATUS s)
{
    return s == STATUS_SUCCESS ? STATUS_RETRY : s;
}

NTSTATUS RedrixPmcUpdate(REDRIX_PMC *pmc, const REDRIX_PORT_CONFIG *p,
                         const REDRIX_EC_PORT *ec, ULONG iomStatus)
{
    if (!p || !ec || !pmc || !pmc->Registers || iomStatus == MAXULONG)
        return STATUS_DEVICE_NOT_READY;
    if (!p->Usb3 || p->Usb3 > RTL_NUMBER_OF(pmc->Links) || !p->Usb2 || p->Usb2 > 15 ||
        p->Hsl < -1 || p->Hsl > 1 || p->Sbu < -1 || p->Sbu > 1)
        return STATUS_DEVICE_CONFIGURATION_ERROR;

    REDRIX_PMC_LINK *link = &pmc->Links[p->Usb3 - 1];
    const BOOLEAN connected = (iomStatus >> 31) != 0;
    const BOOLEAN reportedUfp = (iomStatus & (1u << 10)) != 0;
    const ULONG activity = (iomStatus >> 6) & 15;
    const BOOLEAN hpd = ((iomStatus >> 12) & 1) != 0;
    const UCHAR flags = ec->MuxFlags;
    const BOOLEAN dp = (flags & 2) != 0, tbt = (flags & 0x40) != 0;
    const BOOLEAN usb4 = (flags & 0x80) != 0;
    const BOOLEAN flipped = (flags & 4) != 0, ufp = (ec->Role & 2) == 0;
    const BOOLEAN level = (flags & 0x10) != 0;
    NTSTATUS s;
    if (dp && (flags & 8) && level) link->PendingIrq = TRUE;
    if (!dp || !level) link->PendingIrq = FALSE;
    if (!(ec->Enabled & 2) || (flags & 0xe3) == 0 ||
        (connected && (reportedUfp != ufp || (link->HaveLink && flipped != link->Flipped)))) {
        if (hpd && connected) return Transition(SendShort(pmc, p, Hpd, 0));
        if (connected) return Transition(SendShort(pmc, p, Disconnect, p->Usb2));
        RtlZeroMemory(link, sizeof(*link));
        return STATUS_SUCCESS;
    }
    // Confirm the flags before sending even a CONNECT for an inconsistent snapshot.
    if ((unsigned)dp + (unsigned)tbt + (unsigned)usb4 > 1)
        return STATUS_DEVICE_PROTOCOL_ERROR;
    UCHAR pin = 0;
    if (dp) {
        UCHAR pins = ec->DpPin;
        if (!pins || pins > 32 || (pins & (pins - 1))) return STATUS_NOT_SUPPORTED;
        do { ++pin; pins >>= 1; } while (pins);
    }
    if ((tbt || usb4) && (!ec->CableSpeed || ec->CableSpeed > 3 ||
        ec->CableGeneration > 3 || (ec->ControlFlags & ~0x1f))) return STATUS_NOT_SUPPORTED;
    if (!connected) {
        UCHAR hsl = p->Hsl < 0 ? flipped : (UCHAR)p->Hsl;
        UCHAR sbu = p->Sbu < 0 ? flipped : (UCHAR)p->Sbu;
        s = SendShort(pmc, p, Connect, (UCHAR)(p->Usb2 | (ufp << 4) | (hsl << 5) | (sbu << 6)));
        if (NT_SUCCESS(s)) {
            link->HaveLink = TRUE;
            link->Flipped = flipped;
            link->Pin = 0;
        }
        return Transition(s);
    }
    link->HaveLink = TRUE;
    link->Flipped = flipped;
    ULONG data = ((ULONG)flipped << 1) | ((ULONG)ufp << 3);
    if (usb4 || tbt) {
        if (activity == ActivityTbt || activity == ActivityAltTbtUsb) return STATUS_SUCCESS;
        if (tbt && activity != ActivitySafe) return Transition(SendShort(pmc, p, Safe, 0));
        const UCHAR cable = ec->ControlFlags;
        const BOOLEAN active = (cable & (1 | 2 | 16)) != 0;
        data |= (ULONG)ec->CableSpeed << 25;
        if (active) data |= 1u << 2;
        if (cable & 2) data |= 1u << 18;
        if (cable & 8) data |= 1u << 20;
        if (usb4) {
            data |= 1u << 23;
            if (active) data |= 1u << 28;
        } else {
            if (cable & 4) data |= 1u << 17;
            data |= (ULONG)ec->CableGeneration << 28;
        }
        return Transition(SendAlt(pmc, p, 2, data));
    }
    if (dp) {
        if ((activity != ActivityDp && activity != ActivityDpUsb) ||
            (link->Pin && link->Pin != pin)) {
            if (activity != ActivitySafe) return Transition(SendShort(pmc, p, Safe, 0));
            s = SendAlt(pmc, p, 1, data | ((ULONG)pin << 8));
            if (NT_SUCCESS(s)) link->Pin = pin;
            return Transition(s);
        }
        link->Pin = pin;
        if (hpd != level)
            return Transition(SendShort(pmc, p, Hpd, level ? 0x10 : 0));
        if (link->PendingIrq) {
            s = SendShort(pmc, p, Hpd, 0x30);
            if (NT_SUCCESS(s)) link->PendingIrq = FALSE;
            return s;
        }
        return STATUS_SUCCESS;
    }
    link->Pin = 0;
    if (flags & 0x20)
        return activity == ActivitySafe ? STATUS_SUCCESS : Transition(SendShort(pmc, p, Safe, 0));
    // CONNECT already establishes USB. Windows/EC may report a connected
    // idle, USB2-only, or alternate-capable link; don't detach it repeatedly.
    return STATUS_SUCCESS;
}
