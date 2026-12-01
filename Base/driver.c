// SPDX-License-Identifier: MIT
// REDRIX-specific KMDF lifecycle for the PMC and its read-only IOM companion.
#include "pmc.h"
#include "iom.h"

DRIVER_INITIALIZE DriverEntry;
static EVT_WDF_DRIVER_DEVICE_ADD Add;
static EVT_WDF_DEVICE_PREPARE_HARDWARE Prepare;
static EVT_WDF_DEVICE_RELEASE_HARDWARE Release;
static EVT_WDF_DEVICE_D0_ENTRY Enter;
static EVT_WDF_DEVICE_D0_EXIT Leave;
static EVT_WDF_TIMER Poll;

#define BIOS_ATTEMPT_LIMIT 5u
#define BIOS_RETRY_MS 5000u

typedef struct {
    REDRIX_EC_PORT Last;
    BOOLEAN Acked, RequestedMode, IrqForwarded;
    ULONGLONG NextDiscovery;
    ULONG LastError, LastIom, LastFlags, LastPartner, LastRequest;
    ULONG Failures, Transitions;
    BOOLEAN Paused;
    REDRIX_EC_PORT FailedState;
} PORT;
typedef struct {
    REDRIX_PMC Pmc;
    REDRIX_EC_CAP Caps;
    WDFTIMER Timer;
    WDFKEY Settings;
    volatile LONG Active;
    BOOLEAN IsIom, BiosVerified;
    ULONG BiosAttempts;
    BOOLEAN Ready;
    NTSTATUS ProbeError;
    ULONG LastProbeStage, LastProbeRoles, LastProbeConnection;
    PORT Ports[2];
} REDRIX_CONTEXT;
WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(REDRIX_CONTEXT, Context)
static const REDRIX_PORT_CONFIG Routes[2] = {{1,1,-1,-1},{3,3,-1,-1}};

static NTSTATUS CheckBiosValue(WDFKEY key, PCWSTR name, PCWSTR expected)
{
    WCHAR value[128] = {0};
    ULONG bytes = 0, type = 0;
    UNICODE_STRING prop, want, actual;
    RtlInitUnicodeString(&prop,name);
    RtlInitUnicodeString(&want,expected);
    NTSTATUS status=WdfRegistryQueryValue(key,&prop,sizeof(value),value,&bytes,&type);
    if (status!=STATUS_SUCCESS) return status;
    if (bytes==0 || (type==REG_SZ && bytes==sizeof(WCHAR) && value[0]==0))
        return STATUS_DEVICE_NOT_READY;
    if (type!=REG_SZ || bytes>sizeof(value) || bytes%sizeof(WCHAR)!=0 ||
        value[bytes/sizeof(WCHAR)-1]!=0) return STATUS_DATA_ERROR;
    if (bytes!=(ULONG)want.Length+sizeof(WCHAR)) return STATUS_NOT_SUPPORTED;
    RtlInitUnicodeString(&actual,value);
    return RtlEqualUnicodeString(&actual,&want,TRUE) ? STATUS_SUCCESS : STATUS_NOT_SUPPORTED;
}

static NTSTATUS CheckBios(void)
{
    UNICODE_STRING path = RTL_CONSTANT_STRING(L"\\Registry\\Machine\\HARDWARE\\DESCRIPTION\\System\\BIOS");
    WDFKEY key;
    NTSTATUS status=WdfRegistryOpenKey(NULL,&path,KEY_QUERY_VALUE,WDF_NO_OBJECT_ATTRIBUTES,&key);
    if (status!=STATUS_SUCCESS) return status;
    status=CheckBiosValue(key,L"SystemManufacturer",L"Google");
    if (status==STATUS_SUCCESS) status=CheckBiosValue(key,L"SystemProductName",L"Redrix");
    if (status==STATUS_SUCCESS) status=CheckBiosValue(key,L"BIOSVersion",L"MrChromebox-2609.3");
    WdfRegistryClose(key);
    return status;
}

static BOOLEAN BiosNotAvailable(NTSTATUS status)
{
    return status==STATUS_OBJECT_NAME_NOT_FOUND || status==STATUS_OBJECT_PATH_NOT_FOUND ||
           status==STATUS_NOT_FOUND || status==STATUS_DEVICE_NOT_READY;
}

static VOID Record(REDRIX_CONTEXT *c, PCWSTR name, ULONG value)
{
    UNICODE_STRING key;
    RtlInitUnicodeString(&key,name);
    (void)WdfRegistryAssignULong(c->Settings,&key,value);
}

static BOOLEAN IdMatches(const WCHAR *ids, ULONG bytes, PCWSTR target)
{
    UNICODE_STRING want;
    RtlInitUnicodeString(&want,target);
    for (ULONG i=0; i<bytes/sizeof(WCHAR) && ids[i];) {
        ULONG start=i;
        while (i < bytes/sizeof(WCHAR) && ids[i]) ++i;
        if (i == bytes/sizeof(WCHAR)) break;
        UNICODE_STRING item;
        RtlInitUnicodeString(&item,ids+start);
        if (RtlEqualUnicodeString(&item,&want,TRUE)) return TRUE;
        ++i;
    }
    return FALSE;
}

NTSTATUS DriverEntry(PDRIVER_OBJECT object, PUNICODE_STRING path)
{
    WDF_DRIVER_CONFIG cfg;
    WDFDRIVER driver;
    WDF_DRIVER_CONFIG_INIT(&cfg,Add);
    NTSTATUS s=WdfDriverCreate(object,path,WDF_NO_OBJECT_ATTRIBUTES,&cfg,&driver);
    return NT_SUCCESS(s) ? RedrixIomInitialize(driver) : s;
}

static NTSTATUS Add(WDFDRIVER driver, PWDFDEVICE_INIT init)
{
    UNREFERENCED_PARAMETER(driver);
    WCHAR ids[512];
    ULONG size=0;
    NTSTATUS s=WdfFdoInitQueryProperty(init,DevicePropertyHardwareID,sizeof(ids),ids,&size);
    if (!NT_SUCCESS(s)) return s;
    BOOLEAN iom=IdMatches(ids,size,L"ACPI\\INTC1079");
    if (!iom && !IdMatches(ids,size,L"ACPI\\INTC1026")) return STATUS_NOT_SUPPORTED;
    WDF_OBJECT_ATTRIBUTES a;
    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&a,REDRIX_CONTEXT);
    a.ExecutionLevel=WdfExecutionLevelPassive;
    a.SynchronizationScope=WdfSynchronizationScopeNone;
    WDF_PNPPOWER_EVENT_CALLBACKS p;
    WDF_PNPPOWER_EVENT_CALLBACKS_INIT(&p);
    p.EvtDevicePrepareHardware=iom ? RedrixIomPrepare : Prepare;
    p.EvtDeviceReleaseHardware=iom ? RedrixIomRelease : Release;
    p.EvtDeviceD0Entry=Enter;
    p.EvtDeviceD0Exit=Leave;
    WdfDeviceInitSetPnpPowerEventCallbacks(init,&p);
    WDFDEVICE device;
    s=WdfDeviceCreate(&init,&a,&device);
    if (!NT_SUCCESS(s)) return s;
    REDRIX_CONTEXT *c=Context(device);
    c->IsIom=iom;
    if (iom) {
        s=RedrixIomAttach(device);
        if (!NT_SUCCESS(s)) return s;
    }
    WDF_OBJECT_ATTRIBUTES_INIT(&a);
    a.ParentObject=device;
    s=WdfDriverOpenParametersRegistryKey(WdfDeviceGetDriver(device),KEY_READ|KEY_SET_VALUE,&a,&c->Settings);
    if (!NT_SUCCESS(s)) return s;
    WDF_TIMER_CONFIG timer;
    WDF_TIMER_CONFIG_INIT(&timer,Poll);
    timer.AutomaticSerialization=FALSE;
    WDF_OBJECT_ATTRIBUTES_INIT(&a);
    a.ParentObject=device; a.ExecutionLevel=WdfExecutionLevelPassive;
    return WdfTimerCreate(&timer,&a,&c->Timer);
}

static NTSTATUS Prepare(WDFDEVICE d,WDFCMRESLIST raw,WDFCMRESLIST translated)
{
    UNREFERENCED_PARAMETER(raw);
    return RedrixPmcMap(&Context(d)->Pmc,d,translated);
}
static NTSTATUS Release(WDFDEVICE d,WDFCMRESLIST translated)
{
    UNREFERENCED_PARAMETER(translated);
    RedrixPmcUnmap(&Context(d)->Pmc);
    return STATUS_SUCCESS;
}
static NTSTATUS Enter(WDFDEVICE d,WDF_POWER_DEVICE_STATE previous)
{
    UNREFERENCED_PARAMETER(previous);
    REDRIX_CONTEXT *c=Context(d);
    c->BiosVerified=FALSE;
    c->BiosAttempts=0;
    Record(c,c->IsIom ? L"IomBiosAttempts" : L"PmcBiosAttempts",0);
    Record(c,c->IsIom ? L"IomBiosStatus" : L"PmcBiosStatus",(ULONG)STATUS_PENDING);
    if (!c->IsIom) {
        RedrixPmcResetCache(&c->Pmc);
        RtlZeroMemory(c->Ports,sizeof(c->Ports));
        c->Ready=FALSE; c->ProbeError=STATUS_PENDING;
        c->LastProbeStage=MAXULONG;
        for (UCHAR i=0;i<2;i++) c->Ports[i].LastError=MAXULONG;
        Record(c,L"ProbeReady",0);
        Record(c,L"ProbeStatus",(ULONG)STATUS_PENDING);
    }
    InterlockedExchange(&c->Active,1);
    WdfTimerStart(c->Timer,WDF_REL_TIMEOUT_IN_MS(250));
    return STATUS_SUCCESS;
}
static NTSTATUS Leave(WDFDEVICE d,WDF_POWER_DEVICE_STATE target)
{
    UNREFERENCED_PARAMETER(target);
    REDRIX_CONTEXT *c=Context(d);
    InterlockedExchange(&c->Active,0);
    WdfTimerStop(c->Timer,TRUE);
    WdfTimerStop(c->Timer,TRUE);
    if (c->IsIom) RedrixIomDeactivate(d);
    else Record(c,L"ProbeReady",0);
    return STATUS_SUCCESS;
}

static NTSTATUS Probe(WDFDEVICE d)
{
    REDRIX_CONTEXT *c=Context(d);
    UCHAR count=0;
    ULONG iom=0;
    ULONG stage=1, roles=MAXULONG, connection=MAXULONG;
    NTSTATUS s=RedrixEcPortCount(d,&count);
    if (NT_SUCCESS(s) && count!=RTL_NUMBER_OF(Routes)) s=STATUS_DEVICE_CONFIGURATION_ERROR;
    if (NT_SUCCESS(s)) {
        stage=2;
        s=RedrixEcReadCapabilities(d,&c->Caps);
    }
    for (UCHAR i=0;i<2 && NT_SUCCESS(s);i++) {
        REDRIX_EC_PORT observed={0};
        stage=3+2*i;
        s=RedrixEcReadPortDiagnostic(d,i,&observed,&roles,&connection);
        if (NT_SUCCESS(s)) {
            ++stage;
            s=RedrixIomRead(Routes[i].Usb3,&iom);
        }
    }
    if (NT_SUCCESS(s)) {
        stage=7;
        if (RedrixPmcBusy(&c->Pmc)) s=STATUS_DEVICE_BUSY;
        else stage=8;
    }
    if (stage!=c->LastProbeStage || roles!=c->LastProbeRoles || connection!=c->LastProbeConnection) {
        Record(c,L"ProbeStage",stage);
        Record(c,L"ProbeRawRoles",roles);
        Record(c,L"ProbeRawConnection",connection);
        c->LastProbeStage=stage; c->LastProbeRoles=roles; c->LastProbeConnection=connection;
    }
    return s;
}

static NTSTATUS ServicePort(WDFDEVICE d,UCHAR i,ULONG *iom,ULONG *flags)
{
    REDRIX_CONTEXT *c=Context(d);
    PORT *port=&c->Ports[i];
    REDRIX_EC_PORT ec={0};
    NTSTATUS s=RedrixIomRead(Routes[i].Usb3,iom);
    if (!NT_SUCCESS(s)) return s;
    s=RedrixEcReadPort(d,i,&ec);
    if (!NT_SUCCESS(s)) return s;
    ULONG partner=(ULONG)ec.Enabled | ((ULONG)ec.Role<<8) |
                  ((ULONG)ec.DpPin<<16) | ((ULONG)ec.Polarity<<24);
    if (partner!=port->LastPartner || port->LastError==MAXULONG) {
        Record(c,i ? L"RightPartner" : L"LeftPartner",partner);
        port->LastPartner=partner;
    }
    *flags=ec.MuxFlags;
    REDRIX_EC_PORT stable=ec;
    stable.MuxFlags &= ~8u; // compare steady state separately from the latched HPD IRQ
    if (RtlCompareMemory(&stable,&port->FailedState,sizeof(stable))!=sizeof(stable)) {
        port->Failures=0; port->Transitions=0; port->Paused=FALSE;
        port->FailedState=stable;
    }
    if (port->Paused) return STATUS_DEVICE_HARDWARE_ERROR;
    if (!(ec.Enabled&2)) { port->RequestedMode=FALSE; port->NextDiscovery=0; }
    BOOLEAN changed=RtlCompareMemory(&stable,&port->Last,sizeof(stable))!=sizeof(stable);
    BOOLEAN irq=(ec.MuxFlags & 0x0a)==0x0a;
    if (!irq || changed) port->IrqForwarded=FALSE;
    if (changed || (irq && !port->IrqForwarded)) port->Acked=FALSE;
    REDRIX_EC_PORT apply=ec;
    if (port->IrqForwarded) apply.MuxFlags &= ~8u;
    s=RedrixPmcUpdate(&c->Pmc,&Routes[i],&apply,*iom);
    if (s==STATUS_SUCCESS) {
        port->Last=stable;
        if (irq) port->IrqForwarded=TRUE;
        if (c->Caps.RequireMuxAck && !port->Acked) {
            s=RedrixEcAckMux(d,i);
            if (s==STATUS_SUCCESS) port->Acked=TRUE;
        }
        if (s==STATUS_SUCCESS && irq) {
            s=RedrixEcConsumeHpdIrq(d,i);
            if (s==STATUS_SUCCESS) port->IrqForwarded=FALSE;
        }
        if (s==STATUS_SUCCESS && c->Caps.RequireApModeEntry && (ec.Enabled&7)==7 &&
            (ec.Role&2) && (ec.MuxFlags&0xE2)==0 && !port->RequestedMode &&
            KeQueryInterruptTime()>=port->NextDiscovery) {
            port->NextDiscovery=KeQueryInterruptTime()+10000000ull;
            NTSTATUS request=RedrixEcRequestBestMode(d,i);
            if ((ULONG)request!=port->LastRequest || request==STATUS_SUCCESS)
                Record(c,i ? L"RightModeRequest" : L"LeftModeRequest",(ULONG)request);
            port->LastRequest=(ULONG)request;
            if (request==STATUS_SUCCESS) port->RequestedMode=TRUE;
            else if (request==STATUS_NOT_SUPPORTED) port->NextDiscovery+=40000000ull;
            else if (request!=STATUS_DEVICE_NOT_READY && request!=STATUS_INVALID_DEVICE_STATE) s=request;
        }
    }
    if (s==STATUS_SUCCESS) { port->Transitions=0; port->Failures=0; }
    else if (s==STATUS_RETRY || s==STATUS_DEVICE_BUSY) {
        if (++port->Transitions>=40) port->Paused=TRUE;
    } else if (++port->Failures>=4) port->Paused=TRUE;
    return s;
}

static VOID Poll(WDFTIMER timer)
{
    WDFDEVICE d=(WDFDEVICE)WdfTimerGetParentObject(timer);
    REDRIX_CONTEXT *c=Context(d);
    if (!InterlockedCompareExchange(&c->Active,1,1)) return;
    // Windows can publish the BIOS values after these ACPI devices enter D0.
    // Wait outside the PnP start path, before any EC request or register access.
    if (!c->BiosVerified) {
        NTSTATUS status=CheckBios();
        ++c->BiosAttempts;
        Record(c,c->IsIom ? L"IomBiosAttempts" : L"PmcBiosAttempts",c->BiosAttempts);
        Record(c,c->IsIom ? L"IomBiosStatus" : L"PmcBiosStatus",(ULONG)status);
        if (status!=STATUS_SUCCESS) {
            if (BiosNotAvailable(status) && c->BiosAttempts<BIOS_ATTEMPT_LIMIT) {
                if (InterlockedCompareExchange(&c->Active,1,1))
                    WdfTimerStart(timer,WDF_REL_TIMEOUT_IN_MS(BIOS_RETRY_MS));
            } else {
                WdfDeviceSetFailed(d,WdfDeviceFailedNoRestart);
            }
            return;
        }
        c->BiosVerified=TRUE;
        if (c->IsIom) {
            if (!NT_SUCCESS(RedrixIomActivate(d))) WdfDeviceSetFailed(d,WdfDeviceFailedNoRestart);
            return;
        }
    }
    if (!c->Ready) {
        NTSTATUS s=Probe(d);
        if (s!=c->ProbeError) { Record(c,L"ProbeStatus",(ULONG)s); c->ProbeError=s; }
        if (s==STATUS_SUCCESS) { c->Ready=TRUE; Record(c,L"ProbeReady",1); }
    }
    UNICODE_STRING enable=RTL_CONSTANT_STRING(L"ControlEnabled");
    ULONG enabled=0;
    ULONG interval=1000;
    if (c->Ready && NT_SUCCESS(WdfRegistryQueryULong(c->Settings,&enable,&enabled)) && enabled==1) {
        interval=c->Caps.RequireMuxAck ? 40 : 200;
        for (UCHAR i=0;i<2;i++) {
            ULONG iom=0,flags=0;
            NTSTATUS s=ServicePort(d,i,&iom,&flags);
            if (s==STATUS_RETRY) interval=10;
            PORT *p=&c->Ports[i];
            if ((ULONG)s!=p->LastError || flags!=p->LastFlags || iom!=p->LastIom) {
                Record(c,i ? L"RightStatus" : L"LeftStatus",(ULONG)s);
                Record(c,i ? L"RightIom" : L"LeftIom",iom);
                Record(c,i ? L"RightMux" : L"LeftMux",flags);
                p->LastError=(ULONG)s; p->LastFlags=flags; p->LastIom=iom;
            }
        }
    }
    if (InterlockedCompareExchange(&c->Active,1,1))
        WdfTimerStart(timer,WDF_REL_TIMEOUT_IN_MS(interval));
}
