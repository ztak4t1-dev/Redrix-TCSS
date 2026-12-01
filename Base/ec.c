/* Chrome EC host command wire layouts are from chromiumos/platform/ec/include/ec_commands.h.
 * The private kernel ABI is published by coolstar/crosecbus in crosecbus/driver.h.
 * Nothing in this file opens raw hardware or handles user-mode requests.
 */
#include "ec.h"

#ifdef REDRIX_EC_TEST
static NTSTATUS EcTransfer(WDFDEVICE, ULONG, ULONG, const VOID *, ULONG, VOID *, ULONG);
#else
typedef struct {
    ULONG Version, Command, OutSize, InSize, Result;
    UCHAR Data[252];
} EC_MESSAGE;

typedef struct {
    INTERFACE Header;
    NTSTATUS (*Transfer)(PVOID context, EC_MESSAGE *message);
    BOOLEAN (*CheckFeatures)(PVOID context, INT index);
} EC_BUS_V1;

static const GUID EcBusGuid = {0xd7062676, 0xe3a4, 0x11ec,
    {0xa6, 0xc4, 0x24, 0x4b, 0xfe, 0x99, 0x46, 0xd0}};

typedef struct {
    KMUTEX Gate;
    BOOLEAN Removing;
} EC_TARGET_STATE;
WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(EC_TARGET_STATE, GetEcTargetState)

/* Hold the provider's PnP target open only during a bounded command. Its reference
 * callbacks are no-ops, so synchronize surprise removal with the interface call.
 */
static EVT_WDF_IO_TARGET_QUERY_REMOVE EcQueryRemove;
static NTSTATUS EcQueryRemove(WDFIOTARGET target)
{
    UNREFERENCED_PARAMETER(target);
    return STATUS_UNSUCCESSFUL;
}

static EVT_WDF_IO_TARGET_REMOVE_COMPLETE EcRemoveComplete;
static VOID EcRemoveComplete(WDFIOTARGET target)
{
    EC_TARGET_STATE *state = GetEcTargetState(target);
    KeWaitForSingleObject(&state->Gate, Executive, KernelMode, FALSE, NULL);
    state->Removing = TRUE;
    KeReleaseMutex(&state->Gate, FALSE);
    WdfIoTargetClose(target);
}

/* Only the fixed host commands below are reachable, with fixed buffers. */
static NTSTATUS EcTransfer(WDFDEVICE device, ULONG command, ULONG version,
                           const VOID *out, ULONG outBytes, VOID *in, ULONG inBytes)
{
    DECLARE_CONST_UNICODE_STRING(busName, L"\\DosDevices\\GOOG0004");
    WDF_OBJECT_ATTRIBUTES attributes;
    WDF_IO_TARGET_OPEN_PARAMS open;
    WDFIOTARGET target;
    EC_TARGET_STATE *state;
    EC_BUS_V1 bus = {0};
    EC_MESSAGE message = {0};
    NTSTATUS status;

    PAGED_CODE();
    if (inBytes > sizeof(message.Data) || outBytes > sizeof(message.Data))
        return STATUS_INVALID_BUFFER_SIZE;
    message.Command = command;
    message.Version = version;
    message.InSize = inBytes;
    message.OutSize = outBytes;
    if (outBytes) RtlCopyMemory(message.Data, out, outBytes);

    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attributes, EC_TARGET_STATE);
    status = WdfIoTargetCreate(device, &attributes, &target);
    if (!NT_SUCCESS(status)) return status;
    state = GetEcTargetState(target);
    KeInitializeMutex(&state->Gate, 0);
    WDF_IO_TARGET_OPEN_PARAMS_INIT_OPEN_BY_NAME(&open, &busName, GENERIC_READ);
    open.ShareAccess = FILE_SHARE_READ | FILE_SHARE_WRITE;
    open.EvtIoTargetQueryRemove = EcQueryRemove;
    open.EvtIoTargetRemoveComplete = EcRemoveComplete;
    status = WdfIoTargetOpen(target, &open);
    if (NT_SUCCESS(status)) {
        KeWaitForSingleObject(&state->Gate, Executive, KernelMode, FALSE, NULL);
        if (state->Removing) {
            status = STATUS_DEVICE_REMOVED;
        } else {
            status = WdfIoTargetQueryForInterface(target, &EcBusGuid,
                    &bus.Header, sizeof(bus), 1, NULL);
            if (NT_SUCCESS(status)) {
                if (bus.Header.Size < sizeof(bus) || bus.Header.Version != 1 ||
                    !bus.Header.Context || !bus.Transfer)
                    status = STATUS_NOINTERFACE;
                else
                    status = bus.Transfer(bus.Header.Context, &message);
                if (bus.Header.InterfaceDereference)
                    bus.Header.InterfaceDereference(bus.Header.Context);
            }
        }
        KeReleaseMutex(&state->Gate, FALSE);
    }
    WdfObjectDelete(target);
    if (NT_SUCCESS(status) && message.Result != 0) return STATUS_DEVICE_PROTOCOL_ERROR;
    if (NT_SUCCESS(status) && inBytes) {
        /* The provider may clamp InSize to the transport limit. Variable-length
         * discovery replies are zero-padded. The published bus v1 returns no
         * actual byte count; EC reply framing/checksum are validated by the bus. */
        if (message.InSize < inBytes) {
            if (command != 0x0131 || message.InSize < 28 ||
                28u + message.Data[1] * 28u > message.InSize)
                return STATUS_DEVICE_PROTOCOL_ERROR;
        }
        RtlZeroMemory(in, inBytes);
        RtlCopyMemory(in, message.Data, min(inBytes, message.InSize));
    }
    return status;
}
#endif

NTSTATUS RedrixEcPortCount(WDFDEVICE device, PUCHAR count)
{
    NTSTATUS s = EcTransfer(device, 0x0102, 0, NULL, 0, count, 1);
    if (NT_SUCCESS(s) && *count != 2) return STATUS_DEVICE_CONFIGURATION_ERROR;
    return s;
}

NTSTATUS RedrixEcReadCapabilities(WDFDEVICE device, PREDRIX_EC_CAP caps)
{
    ULONG features[2] = {0};
    NTSTATUS s = EcTransfer(device, 0x000d, 0, NULL, 0, features, sizeof(features));
    RtlZeroMemory(caps, sizeof(*caps));
    if (!NT_SUCCESS(s)) return s;
    if (!(features[1] & (1u << (41 - 32)))) return STATUS_NOT_SUPPORTED;
    caps->RequireApModeEntry = !!(features[1] & (1u << (42 - 32)));
    caps->RequireMuxAck = !!(features[1] & (1u << (43 - 32)));
    return STATUS_SUCCESS;
}

/* The common prefix plus the v0 source and sink PDO arrays is 108 bytes. */
typedef struct {
    UCHAR PdEnabled, Connected, SopConnected, SourceCount;
    UCHAR PowerRole, DataRole, VconnRole, SinkCount;
    UCHAR Polarity, CcState, DpPin, Mux;
    UCHAR TcState[32];
    ULONG Events;
    USHORT SopRevision, CableRevision;
    ULONG SourcePdos[7], SinkPdos[7];
} TYPEC_STATUS_V0;

typedef struct {
    UCHAR Enabled, Role, Polarity, State[32], CcState, DpPin, Reserved;
    UCHAR Flags, Speed, Generation;
} PD_CONTROL_V2;
C_ASSERT(sizeof(TYPEC_STATUS_V0) == 108);
C_ASSERT(sizeof(PD_CONTROL_V2) == 41);
C_ASSERT(FIELD_OFFSET(TYPEC_STATUS_V0, Mux) == 11);
C_ASSERT(FIELD_OFFSET(TYPEC_STATUS_V0, DpPin) == 10);
C_ASSERT(FIELD_OFFSET(TYPEC_STATUS_V0, SopRevision) == 48);
C_ASSERT(FIELD_OFFSET(PD_CONTROL_V2, Flags) == 38);

NTSTATUS RedrixEcReadPort(WDFDEVICE device, UCHAR port, PREDRIX_EC_PORT state)
{
    return RedrixEcReadPortDiagnostic(device, port, state, NULL, NULL);
}

NTSTATUS RedrixEcReadPortDiagnostic(WDFDEVICE device, UCHAR port, PREDRIX_EC_PORT state,
                                    ULONG *rawRoles, ULONG *rawConnection)
{
    TYPEC_STATUS_V0 info;
    UCHAR params[4] = {port, 0, 0, 0}; /* no role, mux or swap change */
    PD_CONTROL_V2 cable;
    NTSTATUS s;

    if (rawRoles) *rawRoles = MAXULONG;
    if (rawConnection) *rawConnection = MAXULONG;
    RtlZeroMemory(state, sizeof(*state));
    if (port >= 2) return STATUS_INVALID_PARAMETER;
    s = EcTransfer(device, 0x0133, 0, &port, 1, &info, sizeof(info));
    if (!NT_SUCCESS(s)) return s;
    if (rawRoles)
        *rawRoles = info.DataRole | ((ULONG)info.PowerRole << 8) |
                    ((ULONG)info.VconnRole << 16) | ((ULONG)info.Polarity << 24);
    if (rawConnection)
        *rawConnection = info.Connected | ((ULONG)info.SopConnected << 8) |
                         ((ULONG)info.PdEnabled << 16) | ((ULONG)info.Mux << 24);
    if (info.Connected > 1 || info.PdEnabled > 1 || info.SopConnected > 1 ||
        info.DataRole > 2 || info.PowerRole > 1 || info.VconnRole > 1 ||
        info.Polarity > 3) return STATUS_DEVICE_PROTOCOL_ERROR;
    /* TYPEC_STATUS returns the full pd_data_role enum, including DISCONNECTED=2.
     * After detach the EC may retain a previous role, pin or polarity. Only the
     * clear/safe mux state is conclusive; wait out stale link or HPD flags. */
    if (!info.Connected) {
        if (info.SopConnected || (info.Mux & ~(0x04u | 0x20u)))
            return STATUS_RETRY;
        state->Enabled = info.PdEnabled;
        return STATUS_SUCCESS;
    }
    if (info.DataRole == 2) return STATUS_RETRY;
    state->Enabled = (UCHAR)(info.PdEnabled | (info.Connected << 1) |
                             (info.SopConnected << 2));
    state->Role = (UCHAR)(info.PowerRole | (info.DataRole << 1) | (info.VconnRole << 2));
    state->Polarity = info.Polarity;
    state->DpPin = info.DpPin;
    state->MuxFlags = info.Mux;
    state->SopRevision = info.SopRevision;
    state->CableRevision = info.CableRevision;
    if (info.Mux & 0xc0) {
        s = EcTransfer(device, 0x0101, 2, params, sizeof(params), &cable, sizeof(cable));
        if (!NT_SUCCESS(s)) return s;
        if (!(cable.Enabled & 2) || cable.Polarity != info.Polarity ||
            ((cable.Role ^ state->Role) & 3)) return STATUS_RETRY;
        state->CableSpeed = cable.Speed;
        state->CableGeneration = cable.Generation;
        state->ControlFlags = cable.Flags;
    }
    return STATUS_SUCCESS;
}

typedef struct {
    USHORT Svid, Count;
    ULONG Vdo[6];
} SVID_MODES;
typedef struct {
    UCHAR IdentityCount, SvidCount;
    USHORT Reserved;
    ULONG Identity[6];
    SVID_MODES Modes[8];
} SOP_DISCOVERY;
C_ASSERT(sizeof(SOP_DISCOVERY) == 252);

static NTSTATUS ReadDiscovery(WDFDEVICE device, UCHAR port, UCHAR partner, SOP_DISCOVERY *disc)
{
    UCHAR params[2] = {port, partner};
    NTSTATUS s = EcTransfer(device, 0x0131, 0, params, sizeof(params), disc, sizeof(*disc));
    if (!NT_SUCCESS(s)) return s;
    if (!disc->IdentityCount) return STATUS_DEVICE_NOT_READY;
    if (disc->IdentityCount > RTL_NUMBER_OF(disc->Identity) ||
        disc->SvidCount > RTL_NUMBER_OF(disc->Modes)) return STATUS_DEVICE_PROTOCOL_ERROR;
    for (ULONG i = 0; i < disc->SvidCount; ++i) {
        if (disc->Modes[i].Count > RTL_NUMBER_OF(disc->Modes[i].Vdo))
            return STATUS_DEVICE_PROTOCOL_ERROR;
    }
    return STATUS_SUCCESS;
}

static BOOLEAN AdvertisesMode(const SOP_DISCOVERY *disc, USHORT svid)
{
    for (ULONG i = 0; i < disc->SvidCount; ++i) {
        if (disc->Modes[i].Svid != svid) continue;
        for (ULONG j = 0; j < disc->Modes[i].Count; ++j) {
            ULONG mode = disc->Modes[i].Vdo[j];
            if (svid == 0xff01 && (mode & 1)) return TRUE;       /* DP UFP_D */
            if (svid == 0x8087 && (mode & 0xffff) == 1) return TRUE; /* TBT */
        }
    }
    return FALSE;
}

NTSTATUS RedrixEcRequestBestMode(WDFDEVICE device, UCHAR port)
{
    REDRIX_EC_CAP caps;
    REDRIX_EC_PORT state;
    UCHAR enter[132] = {port, 2}; /* TYPEC_CONTROL_COMMAND_ENTER_MODE */
    SOP_DISCOVERY disc, cable;
    BOOLEAN usb4, thunderbolt;
    NTSTATUS s;

    if (port >= 2) return STATUS_INVALID_PARAMETER;
    s = RedrixEcReadCapabilities(device, &caps);
    if (!NT_SUCCESS(s)) return s;
    if (!caps.RequireApModeEntry) return STATUS_NOT_SUPPORTED;
    s = RedrixEcReadPort(device, port, &state);
    if (!NT_SUCCESS(s)) return s;
    if ((state.Enabled & 7) != 7 || !(state.Role & 2) || (state.MuxFlags & 0xe2))
        return STATUS_INVALID_DEVICE_STATE;
    s = ReadDiscovery(device, port, 0, &disc);
    if (!NT_SUCCESS(s)) return s;
    ULONG product = (disc.Identity[0] >> 27) & 7;
    usb4 = state.SopRevision >= 0x3000 && (product == 1 || product == 2) &&
           disc.IdentityCount >= 4 && !!(disc.Identity[3] & (1u << 27));
    thunderbolt = AdvertisesMode(&disc, 0x8087);
    if (usb4 || thunderbolt) {
        s = ReadDiscovery(device, port, 1, &cable);
        if (!NT_SUCCESS(s)) return s;
        if (cable.IdentityCount < 4) return STATUS_DEVICE_NOT_READY;
        ULONG cableType = (cable.Identity[0] >> 27) & 7;
        ULONG speed = cable.Identity[3] & 7;
        BOOLEAN passive = cableType == 3 && speed >= 1 && speed <= 3;
        BOOLEAN active = cableType == 4;
        BOOLEAN usb4Active = active && state.CableRevision >= 0x3000 &&
            cable.IdentityCount >= 5 && ((cable.Identity[3] >> 21) & 7) == 3 &&
            !(cable.Identity[4] & (1u << 8)) && speed >= 1 && speed <= 3;
        if (usb4 && (passive || usb4Active)) enter[4] = 2;
        else if (thunderbolt && (passive || (active && AdvertisesMode(&cable, 0x8087))))
            enter[4] = 1;
    }
    if (enter[4] == 0 && !AdvertisesMode(&disc, 0xff01))
        return disc.SvidCount ? STATUS_NOT_SUPPORTED : STATUS_DEVICE_NOT_READY;
    /* The EC verifies the port, cable and partner again before any wire negotiation. */
    return EcTransfer(device, 0x0132, 0, enter, sizeof(enter), NULL, 0);
}

NTSTATUS RedrixEcConsumeHpdIrq(WDFDEVICE device, UCHAR port)
{
    UCHAR flags;
    if (port >= 2) return STATUS_INVALID_PARAMETER;
    return EcTransfer(device, 0x011a, 0, &port, 1, &flags, sizeof(flags));
}

NTSTATUS RedrixEcAckMux(WDFDEVICE device, UCHAR port)
{
    if (port >= 2) return STATUS_INVALID_PARAMETER;
    return EcTransfer(device, 0x0603, 0, &port, 1, NULL, 0);
}
