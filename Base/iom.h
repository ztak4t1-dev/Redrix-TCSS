#pragma once

#include <ntddk.h>
#include <wdf.h>

_IRQL_requires_(PASSIVE_LEVEL)
NTSTATUS RedrixIomInitialize(_In_ WDFDRIVER Driver);

EVT_WDF_DEVICE_PREPARE_HARDWARE RedrixIomPrepare;
EVT_WDF_DEVICE_RELEASE_HARDWARE RedrixIomRelease;
NTSTATUS RedrixIomAttach(_In_ WDFDEVICE Device);
NTSTATUS RedrixIomActivate(_In_ WDFDEVICE Device);
VOID RedrixIomDeactivate(_In_ WDFDEVICE Device);

_IRQL_requires_(PASSIVE_LEVEL)
NTSTATUS RedrixIomRead(_In_ UCHAR Usb3OneBased, _Out_ PULONG RawStatus);
