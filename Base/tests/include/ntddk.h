// Host-only definitions to exercise the production state machine without any device.
#pragma once
#include <stdint.h>
#include <string.h>
typedef uint8_t UCHAR, BOOLEAN, *PUCHAR;
typedef uint16_t USHORT;
typedef int8_t CHAR;
typedef uint32_t ULONG;
typedef int32_t NTSTATUS;
typedef void VOID;
#define TRUE 1
#define FALSE 0
#define MAXULONG UINT32_MAX
#define RTL_NUMBER_OF(a) (sizeof(a) / sizeof((a)[0]))
#define RtlZeroMemory(a,n) memset(a,0,n)
#define RtlCopyMemory memcpy
#define NT_SUCCESS(s) ((s) >= 0)
#define STATUS_SUCCESS ((NTSTATUS)0)
#define STATUS_RETRY ((NTSTATUS)-1)
#define STATUS_DEVICE_NOT_READY ((NTSTATUS)-2)
#define STATUS_DEVICE_CONFIGURATION_ERROR ((NTSTATUS)-3)
#define STATUS_DEVICE_PROTOCOL_ERROR ((NTSTATUS)-4)
#define STATUS_NOT_SUPPORTED ((NTSTATUS)-5)
#define STATUS_IO_DEVICE_ERROR ((NTSTATUS)-6)
