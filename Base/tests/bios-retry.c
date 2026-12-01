// Host-side test of the real BIOS check and passive timer callbacks.
#include <stdio.h>
#include <stdlib.h>
#include <wchar.h>
#include "pmc.h"

typedef int32_t LONG;
typedef uint64_t ULONGLONG;
typedef wchar_t WCHAR;
typedef const WCHAR *PCWSTR;
typedef void *WDFTIMER, *WDFKEY;
typedef unsigned WDF_POWER_DEVICE_STATE;
typedef struct { USHORT Length; PCWSTR Buffer; } UNICODE_STRING;
#define RTL_CONSTANT_STRING(x) { (USHORT)(sizeof(x)-sizeof(WCHAR)), x }
#define REG_SZ 1
#define STATUS_DATA_ERROR ((NTSTATUS)-10)
#define STATUS_OBJECT_NAME_NOT_FOUND ((NTSTATUS)-11)
#define STATUS_OBJECT_PATH_NOT_FOUND ((NTSTATUS)-12)
#define STATUS_NOT_FOUND ((NTSTATUS)-13)
#define STATUS_DEVICE_BUSY ((NTSTATUS)-14)
#define STATUS_PENDING ((NTSTATUS)0x103)
#define KEY_QUERY_VALUE 1
#define WDF_NO_OBJECT_ATTRIBUTES NULL
#define UNREFERENCED_PARAMETER(x) (void)(x)
#define WDF_REL_TIMEOUT_IN_MS(x) (x)
#define WdfDeviceFailedNoRestart 1
#define CHECK(e) do { if (!(e)) { fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #e); exit(1); } } while (0)

#include "bios-types.h"

struct fixture {
    REDRIX_CONTEXT ctx;
    unsigned due, failures, polls, controls, published, opens, closes;
    ULONG attemptsRecorded, biosStatus, probeReady;
};
static const WCHAR *fieldNames[] = { L"SystemManufacturer", L"SystemProductName", L"BIOSVersion" };
static const WCHAR *expectedValues[] = { L"Google", L"Redrix", L"MrChromebox-2609.3" };
static struct {
    NTSTATUS openStatus;
    NTSTATUS valueStatus[3];
    const WCHAR *value[3];
    int type[3], lengthOverride[3];
} bios;
static struct fixture *callback;
static REDRIX_CONTEXT *Context(WDFDEVICE d) { return &((struct fixture*)d)->ctx; }

static void RtlInitUnicodeString(UNICODE_STRING *s, PCWSTR value) {
    s->Buffer=value;
    s->Length=(USHORT)(wcslen(value)*sizeof(WCHAR));
}
static BOOLEAN RtlEqualUnicodeString(const UNICODE_STRING *a, const UNICODE_STRING *b, BOOLEAN ignoreCase) {
    CHECK(ignoreCase);
    return a->Length==b->Length && _wcsnicmp(a->Buffer,b->Buffer,a->Length/sizeof(WCHAR))==0;
}
static NTSTATUS WdfRegistryOpenKey(WDFKEY parent, const UNICODE_STRING *path, int access, void *attrs, WDFKEY *key) {
    CHECK(!parent && access==KEY_QUERY_VALUE && !attrs && wcsstr(path->Buffer,L"System\\BIOS"));
    callback->opens++;
    if (bios.openStatus==0) *key=&bios;
    return bios.openStatus;
}
static NTSTATUS WdfRegistryQueryValue(WDFKEY key, const UNICODE_STRING *name, ULONG capacity,
                                      void *value, ULONG *length, ULONG *type) {
    CHECK(key==&bios);
    for (int n=0;n<3;n++) {
        if (wcscmp(name->Buffer,fieldNames[n])!=0) continue;
        if (bios.valueStatus[n]!=0) return bios.valueStatus[n];
        ULONG bytes=(ULONG)((wcslen(bios.value[n])+1)*sizeof(WCHAR));
        CHECK(bytes<=capacity);
        memcpy(value,bios.value[n],bytes);
        *length=bios.lengthOverride[n]>=0 ? (ULONG)bios.lengthOverride[n] : bytes;
        *type=(ULONG)bios.type[n];
        return STATUS_SUCCESS;
    }
    CHECK(0); return STATUS_NOT_FOUND;
}
static void WdfRegistryClose(WDFKEY key) { CHECK(key==&bios); callback->closes++; }
static NTSTATUS WdfRegistryAssignULong(WDFKEY key, const UNICODE_STRING *name, ULONG v) {
    struct fixture *f=key;
    const WCHAR *nameText=name->Buffer;
    if (wcscmp(nameText,L"PmcBiosAttempts")==0 || wcscmp(nameText,L"IomBiosAttempts")==0) {
        CHECK((nameText[0]==L'I')==!!f->ctx.IsIom); f->attemptsRecorded=v;
    } else if (wcscmp(nameText,L"PmcBiosStatus")==0 || wcscmp(nameText,L"IomBiosStatus")==0) {
        CHECK((nameText[0]==L'I')==!!f->ctx.IsIom); f->biosStatus=v;
    } else {
        CHECK(!f->ctx.IsIom);
        if (wcscmp(nameText,L"ProbeReady")==0) f->probeReady=v;
    }
    return STATUS_SUCCESS;
}
static NTSTATUS WdfRegistryQueryULong(WDFKEY key, const UNICODE_STRING *name, ULONG *value) {
    CHECK(key && wcscmp(name->Buffer,L"ControlEnabled")==0); *value=1; return STATUS_SUCCESS;
}
static LONG InterlockedExchange(volatile LONG *v, LONG val) { LONG old=*v; *v=val; return old; }
static LONG InterlockedCompareExchange(volatile LONG *v, LONG val, LONG expected) {
    LONG old=*v; if (old==expected) *v=val; return old;
}
static WDFDEVICE WdfTimerGetParentObject(WDFTIMER timer) { return timer; }
static void WdfTimerStart(WDFTIMER timer, unsigned due) { ((struct fixture*)timer)->due=due; }
static void WdfTimerStop(WDFTIMER timer, BOOLEAN wait) { CHECK(wait); ((struct fixture*)timer)->due=0; }
static void WdfDeviceSetFailed(WDFDEVICE d, unsigned action) {
    CHECK(action==WdfDeviceFailedNoRestart); ((struct fixture*)d)->failures++;
}
VOID RedrixPmcResetCache(REDRIX_PMC *pmc) { memset(pmc->Links,0,sizeof(pmc->Links)); }
static NTSTATUS RedrixIomActivate(WDFDEVICE d) {
    struct fixture *f=d; CHECK(f->ctx.IsIom && f->ctx.Active && f->ctx.BiosVerified);
    f->published++; return STATUS_SUCCESS;
}
static void RedrixIomDeactivate(WDFDEVICE d) { ((struct fixture*)d)->published=0; }
static NTSTATUS Probe(WDFDEVICE d) {
    struct fixture *f=d; CHECK(!f->ctx.IsIom && f->ctx.Active && f->ctx.BiosVerified);
    f->polls++; return STATUS_SUCCESS;
}
static NTSTATUS ServicePort(WDFDEVICE d,UCHAR port,ULONG *iom,ULONG *flags) {
    struct fixture *f=d; CHECK(!f->ctx.IsIom && f->ctx.Active && f->ctx.BiosVerified && port<=1);
    *iom=0; *flags=0; f->controls++; return STATUS_SUCCESS;
}

#include "bios-code.h"

static void reset(struct fixture *f, BOOLEAN iom) {
    memset(f,0,sizeof(*f)); memset(&bios,0,sizeof(bios));
    for (int i=0;i<3;i++) {
        bios.value[i]=expectedValues[i]; bios.type[i]=REG_SZ; bios.lengthOverride[i]=-1;
    }
    callback=f; f->ctx.IsIom=iom; f->ctx.Timer=f; f->ctx.Settings=f;
    CHECK(Enter(f,0)==STATUS_SUCCESS && f->due==250);
}
static void tick(struct fixture *f) { CHECK(f->due); f->due=0; Poll(f); }
static void limits_and_recovery(BOOLEAN iom) {
    for (unsigned match=1;match<=6;match++) {
        struct fixture f; reset(&f,iom);
        for (unsigned current=1;current<=5;current++) {
            bios.openStatus=current<match ? STATUS_OBJECT_PATH_NOT_FOUND : STATUS_SUCCESS;
            tick(&f);
            CHECK(f.attemptsRecorded==current);
            if (current==match) {
                CHECK(f.ctx.BiosVerified && f.biosStatus==0 && f.closes==1 && f.failures==0);
                if (iom) CHECK(f.published==1 && f.due==0 && f.controls==0);
                else {
                    CHECK(f.polls==1 && f.controls==2 && f.probeReady==1 && f.due>0);
                    tick(&f); CHECK(f.opens==current && f.polls==1 && f.controls==4);
                }
                break;
            }
            CHECK(!f.ctx.BiosVerified && !f.published && !f.controls && !f.polls && f.closes==0);
            CHECK(f.biosStatus==(ULONG)STATUS_OBJECT_PATH_NOT_FOUND);
            if (current<5) CHECK(f.due==5000 && !f.failures);
            else CHECK(!f.due && f.failures==1 && f.opens==5);
        }
        CHECK(Leave(&f,0)==STATUS_SUCCESS && !f.due && !f.published);
    }
}
static void malformed_and_power(BOOLEAN iom) {
    struct fixture f;
    for (int i=0;i<3;i++) {
        reset(&f,iom); bios.value[i]=L"Other BIOS"; tick(&f);
        CHECK(f.failures==1 && !f.due && f.opens==1 && f.closes==1 && f.biosStatus==(ULONG)STATUS_NOT_SUPPORTED);
        reset(&f,iom); bios.value[i]=L""; tick(&f);
        CHECK(f.failures==0 && f.due==5000 && f.biosStatus==(ULONG)STATUS_DEVICE_NOT_READY);
        reset(&f,iom); bios.valueStatus[i]=STATUS_OBJECT_NAME_NOT_FOUND; tick(&f);
        CHECK(f.failures==0 && f.due==5000 && f.biosStatus==(ULONG)STATUS_OBJECT_NAME_NOT_FOUND);
        reset(&f,iom); bios.type[i]=4; tick(&f);
        CHECK(f.failures==1 && f.due==0 && f.biosStatus==(ULONG)STATUS_DATA_ERROR);
        reset(&f,iom); bios.lengthOverride[i]=1; tick(&f);
        CHECK(f.failures==1 && f.biosStatus==(ULONG)STATUS_DATA_ERROR);
    }
    reset(&f,iom); bios.openStatus=STATUS_PENDING; tick(&f);
    CHECK(f.failures==1 && !f.ctx.BiosVerified && !f.polls && !f.published && !f.due);
    reset(&f,iom); bios.openStatus=STATUS_OBJECT_NAME_NOT_FOUND; tick(&f);
    CHECK(f.due==5000 && f.ctx.BiosAttempts==1);
    CHECK(Leave(&f,0)==0 && !f.due && !f.published);
    Poll(&f); CHECK(f.opens==1 && f.ctx.BiosAttempts==1 && !f.polls && !f.published);
    bios.openStatus=STATUS_SUCCESS;
    CHECK(Enter(&f,0)==0 && f.ctx.BiosAttempts==0 && !f.ctx.BiosVerified);
    tick(&f); CHECK(f.opens==2 && f.ctx.BiosAttempts==1 && f.ctx.BiosVerified);
    if (iom) CHECK(f.published==1); else CHECK(f.controls==2);
    CHECK(Leave(&f,0)==0 && !f.due && !f.published);
}
int main(void) {
    static const WCHAR ids[]=L"ACPI\\VEN_INTC&DEV_1079\0ACPI\\INTC1079\0";
    CHECK(IdMatches(ids,sizeof(ids),L"ACPI\\INTC1079"));
    CHECK(!IdMatches(ids,sizeof(ids),L"ACPI\\INTC1026"));
    for (BOOLEAN iom=0;iom<=1;iom++) {
        limits_and_recovery(iom); malformed_and_power(iom);
        printf("%s: five-attempt cap, 5 s retries, match on each attempt, terminal mismatch, power-down and new D0 entry passed\n",iom?"IOM":"PMC");
    }
    return 0;
}
