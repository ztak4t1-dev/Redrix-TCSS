// SPDX-License-Identifier: MIT
#include "iom.h"

// INTC1079 (Alder Lake): Intel's intel_pmc_mux.c specifies four-byte
// status registers starting at +0x160. REDRIX routes ports 1 and 3.
#define ADL_PORT_STATUS_OFFSET 0x160u
#define REDRIX_STATUS_WINDOW (3 * sizeof(ULONG))

typedef struct {
    PULONG StatusWindow;
} REDRIX_IOM_CONTEXT;

WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(REDRIX_IOM_CONTEXT, RedrixIomContext)

static WDFWAITLOCK IomLock;
static WDFDEVICE ActiveIom;

NTSTATUS RedrixIomInitialize(_In_ WDFDRIVER Driver)
{
    WDF_OBJECT_ATTRIBUTES attributes;
    WDF_OBJECT_ATTRIBUTES_INIT(&attributes);
    attributes.ParentObject = Driver;
    return WdfWaitLockCreate(&attributes, &IomLock);
}

NTSTATUS RedrixIomAttach(_In_ WDFDEVICE Device)
{
    WDF_OBJECT_ATTRIBUTES attributes;
    PVOID context;
    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attributes, REDRIX_IOM_CONTEXT);
    return WdfObjectAllocateContext(Device, &attributes, &context);
}

NTSTATUS RedrixIomPrepare(WDFDEVICE Device, WDFCMRESLIST Raw,
                          WDFCMRESLIST Translated)
{
    PCM_PARTIAL_RESOURCE_DESCRIPTOR region = NULL;
    PHYSICAL_ADDRESS address;
    REDRIX_IOM_CONTEXT *context = RedrixIomContext(Device);
    UNREFERENCED_PARAMETER(Raw);

    for (ULONG i = 0; i < WdfCmResourceListGetCount(Translated); ++i) {
        PCM_PARTIAL_RESOURCE_DESCRIPTOR candidate =
            WdfCmResourceListGetDescriptor(Translated, i);
        if (!candidate || candidate->Type != CmResourceTypeMemory)
            continue;
        if (region)
            return STATUS_DEVICE_CONFIGURATION_ERROR;
        region = candidate;
    }

    if (!region ||
        region->u.Memory.Length < ADL_PORT_STATUS_OFFSET + REDRIX_STATUS_WINDOW ||
        region->u.Memory.Start.QuadPart <= 0 ||
        (region->u.Memory.Start.QuadPart & (sizeof(ULONG) - 1)) != 0 ||
        region->u.Memory.Start.QuadPart > MAXLONGLONG - (LONGLONG)ADL_PORT_STATUS_OFFSET - (LONGLONG)REDRIX_STATUS_WINDOW)
        return STATUS_DEVICE_CONFIGURATION_ERROR;

    address.QuadPart = region->u.Memory.Start.QuadPart + ADL_PORT_STATUS_OFFSET;
    context->StatusWindow = (PULONG)MmMapIoSpaceEx(address, REDRIX_STATUS_WINDOW,
                                                   PAGE_READONLY | PAGE_NOCACHE);
    return context->StatusWindow ? STATUS_SUCCESS : STATUS_INSUFFICIENT_RESOURCES;
}

NTSTATUS RedrixIomActivate(WDFDEVICE Device)
{
    NTSTATUS status = STATUS_SUCCESS;
    WdfWaitLockAcquire(IomLock, NULL);
    if (!RedrixIomContext(Device)->StatusWindow || (ActiveIom && ActiveIom != Device))
        status = STATUS_DEVICE_CONFIGURATION_ERROR;
    else
        ActiveIom = Device;
    WdfWaitLockRelease(IomLock);
    return status;
}

VOID RedrixIomDeactivate(WDFDEVICE Device)
{
    WdfWaitLockAcquire(IomLock, NULL);
    if (ActiveIom == Device)
        ActiveIom = NULL;
    WdfWaitLockRelease(IomLock);
}

NTSTATUS RedrixIomRelease(WDFDEVICE Device, WDFCMRESLIST Translated)
{
    REDRIX_IOM_CONTEXT *context = RedrixIomContext(Device);
    UNREFERENCED_PARAMETER(Translated);
    WdfWaitLockAcquire(IomLock, NULL);
    if (ActiveIom == Device)
        ActiveIom = NULL;
    if (context->StatusWindow) {
        MmUnmapIoSpace(context->StatusWindow, REDRIX_STATUS_WINDOW);
        context->StatusWindow = NULL;
    }
    WdfWaitLockRelease(IomLock);
    return STATUS_SUCCESS;
}

NTSTATUS RedrixIomRead(_In_ UCHAR Usb3OneBased, _Out_ PULONG RawStatus)
{
    NTSTATUS status = STATUS_DEVICE_NOT_READY;
    *RawStatus = 0;
    if (Usb3OneBased != 1 && Usb3OneBased != 3)
        return STATUS_INVALID_PARAMETER;

    WdfWaitLockAcquire(IomLock, NULL);
    if (ActiveIom) {
        ULONG value = READ_REGISTER_ULONG(RedrixIomContext(ActiveIom)->StatusWindow +
                                          Usb3OneBased - 1);
        if (value != MAXULONG) {
            *RawStatus = value;
            status = STATUS_SUCCESS;
        }
    }
    WdfWaitLockRelease(IomLock);
    return status;
}
