#ifdef KVM_NATIVE_SAS
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <sddl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

/* The PowerShell runner extracts this include verbatim from the production SAS region. */
static HKEY sasFixture;
static WCHAR sasFixturePath[160];
static LONG sasQueries, sasWrites, sasDeletes, sasCalls;
static LONG sasFailQuery, sasFailWrite, sasFailDelete, sasFailOpen;
static LONG sasExternalChange, sasBlockCallback;
static HANDLE sasEntered, sasContinue, sasSecondStarted;
static LONG sasReports;
static char sasLastReport[256];

static void sasCleanup(void)
{
	if (sasFixture != NULL)
	{
		RegDeleteValueW(sasFixture, L"SoftwareSASGeneration");
		RegCloseKey(sasFixture);
		sasFixture = NULL;
		RegDeleteKeyW(HKEY_CURRENT_USER, sasFixturePath);
	}
}

static void sasCheck(int condition, const char *expression, int line)
{
	if (!condition)
	{
		fprintf(stderr, "sas FAIL line %d: %s (Win32=%lu)\n", line, expression, GetLastError());
		exit(1);
	}
}
#define SAS_CHECK(expression) sasCheck(!!(expression), #expression, __LINE__)

static LSTATUS WINAPI sasOpen(HKEY root, LPCWSTR path, DWORD options, REGSAM access, PHKEY key)
{
	SAS_CHECK(root == HKEY_LOCAL_MACHINE);
	SAS_CHECK(wcscmp(path, L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Policies\\System") == 0);
	SAS_CHECK(options == 0 && access == (KEY_QUERY_VALUE | KEY_SET_VALUE));
	if (sasFailOpen) { return ERROR_ACCESS_DENIED; }
	return RegOpenKeyExW(HKEY_CURRENT_USER, sasFixturePath, options, access, key);
}

static LSTATUS WINAPI sasQuery(HKEY key, LPCWSTR name, LPDWORD reserved, LPDWORD type, LPBYTE data, LPDWORD size)
{
	if (InterlockedIncrement(&sasQueries) == sasFailQuery) { return ERROR_ACCESS_DENIED; }
	return RegQueryValueExW(key, name, reserved, type, data, size);
}

static LSTATUS WINAPI sasSet(HKEY key, LPCWSTR name, DWORD reserved, DWORD type, const BYTE *data, DWORD size)
{
	if (InterlockedIncrement(&sasWrites) == sasFailWrite) { return ERROR_ACCESS_DENIED; }
	return RegSetValueExW(key, name, reserved, type, data, size);
}

static LSTATUS WINAPI sasDelete(HKEY key, LPCWSTR name)
{
	InterlockedIncrement(&sasDeletes);
	if (sasFailDelete) { return ERROR_ACCESS_DENIED; }
	return RegDeleteValueW(key, name);
}

static void WINAPI sasReport(LPCSTR message)
{
	InterlockedIncrement(&sasReports);
	SAS_CHECK(strcpy_s(sasLastReport, sizeof(sasLastReport), message) == 0);
}

#define RegOpenKeyExW sasOpen
#define RegQueryValueExW sasQuery
#define RegSetValueExW sasSet
#define RegDeleteValueW sasDelete
#define OutputDebugStringA sasReport
#define ILibRemoteLogging_printf(...) ((void)0)
#include "kvm-sas-production.inc"
#undef ILibRemoteLogging_printf
#undef OutputDebugStringA
#undef RegDeleteValueW
#undef RegSetValueExW
#undef RegQueryValueExW
#undef RegOpenKeyExW

static void sasReset(void)
{
	sasQueries = sasWrites = sasDeletes = sasCalls = 0;
	sasFailQuery = sasFailWrite = sasFailDelete = sasFailOpen = 0;
	sasExternalChange = sasBlockCallback = 0;
	sasReports = 0;
	sasLastReport[0] = 0;
	SAS_CHECK(ResetEvent(sasEntered));
	SAS_CHECK(ResetEvent(sasContinue));
	SAS_CHECK(ResetEvent(sasSecondStarted));
}

static void sasPut(DWORD type, const void *data, DWORD size)
{
	SAS_CHECK(RegSetValueExW(sasFixture, L"SoftwareSASGeneration", 0, type, (const BYTE *)data, size) == ERROR_SUCCESS);
}

static void sasAbsent(void)
{
	LSTATUS status = RegDeleteValueW(sasFixture, L"SoftwareSASGeneration");
	SAS_CHECK(status == ERROR_SUCCESS || status == ERROR_FILE_NOT_FOUND);
}

static void sasExpect(BOOL exists, DWORD expectedType, const void *expected, DWORD expectedSize)
{
	BYTE data[512];
	DWORD size = sizeof(data), type = 0;
	LSTATUS status = RegQueryValueExW(sasFixture, L"SoftwareSASGeneration", NULL, &type, data, &size);
	if (!exists)
	{
		SAS_CHECK(status == ERROR_FILE_NOT_FOUND);
		return;
	}
	SAS_CHECK(status == ERROR_SUCCESS);
	if (type != expectedType || size != expectedSize)
	{
		fprintf(stderr, "sas snapshot mismatch: expected type=%lu bytes=%lu; actual type=%lu bytes=%lu\n", expectedType, expectedSize, type, size);
	}
	SAS_CHECK(type == expectedType && size == expectedSize);
	SAS_CHECK(size == 0 || memcmp(data, expected, size) == 0);
}

static VOID WINAPI sasCallback(BOOL asUser)
{
	DWORD value = 2, size = sizeof(value), type;
	LONG call = InterlockedIncrement(&sasCalls);
	SAS_CHECK(asUser == FALSE);
	SAS_CHECK(RegQueryValueExW(sasFixture, L"SoftwareSASGeneration", NULL, &type, (BYTE *)&value, &size) == ERROR_SUCCESS);
	SAS_CHECK(type == REG_DWORD && size == sizeof(value) && (value == 1 || value == 3));
	if (sasExternalChange == 1)
	{
		value = 2;
		sasPut(REG_DWORD, &value, sizeof(value));
	}
	else if (sasExternalChange == 2)
	{
		sasAbsent();
	}
	else if (sasExternalChange == 3)
	{
		const BYTE bytes[] = { 0, 1, 2, 3, 4, 5 };
		sasPut(REG_BINARY, bytes, sizeof(bytes));
	}
	if (sasBlockCallback && call == 1)
	{
		SAS_CHECK(SetEvent(sasEntered));
		SAS_CHECK(WaitForSingleObject(sasContinue, 10000) == WAIT_OBJECT_0);
	}
}

static DWORD WINAPI sasThread(LPVOID second)
{
	if (second != NULL) { SAS_CHECK(SetEvent(sasSecondStarted)); }
	return kvm_sendSas(sasCallback);
}

static void sasMutexSecurity(void)
{
	HANDLE mutex;
	BYTE buffer[512];
	DWORD needed;
	BOOL present, defaulted;
	PACL acl;
	SECURITY_DESCRIPTOR_CONTROL control;
	DWORD revision;
	unsigned int i;
	BOOL system = FALSE, administrators = FALSE;

	mutex = OpenMutexA(READ_CONTROL, FALSE, "Global\\MeshAgentSoftwareSASGeneration");
	SAS_CHECK(mutex != NULL);
	SAS_CHECK(GetKernelObjectSecurity(mutex, DACL_SECURITY_INFORMATION, buffer, sizeof(buffer), &needed));
	SAS_CHECK(GetSecurityDescriptorControl(buffer, &control, &revision));
	SAS_CHECK((control & SE_DACL_PROTECTED) != 0);
	SAS_CHECK(GetSecurityDescriptorDacl(buffer, &present, &acl, &defaulted));
	SAS_CHECK(present && acl != NULL && acl->AceCount == 2);
	for (i = 0; i < acl->AceCount; ++i)
	{
		ACCESS_ALLOWED_ACE *ace;
		SAS_CHECK(GetAce(acl, i, (LPVOID *)&ace));
		SAS_CHECK(ace->Header.AceType == ACCESS_ALLOWED_ACE_TYPE);
		SAS_CHECK((ace->Mask & MUTEX_ALL_ACCESS) == MUTEX_ALL_ACCESS);
		if (IsWellKnownSid(&ace->SidStart, WinLocalSystemSid)) { system = TRUE; }
		else if (IsWellKnownSid(&ace->SidStart, WinBuiltinAdministratorsSid)) { administrators = TRUE; }
		else { SAS_CHECK(FALSE); }
	}
	SAS_CHECK(system && administrators);
	SAS_CHECK(CloseHandle(mutex));
}

int test_sas(void)
{
	DWORD value, exitCode;
	const BYTE raw[] = { 0xff, 0x00, 0x34, 0xd8, 0x01, 0x00, 0x00, 0x00 };
	const BYTE external[] = { 0, 1, 2, 3, 4, 5 };
	HANDLE first, second;
	int i;

	SAS_CHECK(swprintf_s(sasFixturePath, sizeof(sasFixturePath) / sizeof(WCHAR), L"Software\\MeshAgentKvmSasTest-%lu-%lu", GetCurrentProcessId(), GetTickCount()) > 0);
	SAS_CHECK(RegCreateKeyExW(HKEY_CURRENT_USER, sasFixturePath, 0, NULL, 0, KEY_ALL_ACCESS, NULL, &sasFixture, NULL) == ERROR_SUCCESS);
	SAS_CHECK(atexit(sasCleanup) == 0);
	sasEntered = CreateEventW(NULL, TRUE, FALSE, NULL);
	sasContinue = CreateEventW(NULL, TRUE, FALSE, NULL);
	sasSecondStarted = CreateEventW(NULL, TRUE, FALSE, NULL);
	SAS_CHECK(sasEntered != NULL && sasContinue != NULL && sasSecondStarted != NULL);

	sasReset();
	sasAbsent();
	SAS_CHECK(kvm_sendSas(sasCallback) == ERROR_SUCCESS);
	sasExpect(FALSE, 0, NULL, 0);
	SAS_CHECK(sasCalls == 1 && sasWrites == 1 && sasDeletes == 1);
	for (value = 0; value <= 3; ++value)
	{
		sasReset();
		sasPut(REG_DWORD, &value, sizeof(value));
		SAS_CHECK(kvm_sendSas(sasCallback) == ERROR_SUCCESS);
		sasExpect(TRUE, REG_DWORD, &value, sizeof(value));
		SAS_CHECK(sasCalls == 1 && sasDeletes == 0);
		SAS_CHECK(sasWrites == ((value == 1 || value == 3) ? 0 : 2));
	}
	for (i = 0; i < 3; ++i)
	{
		DWORD type = i == 0 ? REG_SZ : REG_BINARY;
		DWORD size = i == 2 ? 0 : sizeof(raw);
		sasReset();
		sasPut(type, raw, size);
		sasExpect(TRUE, type, raw, size);
		SAS_CHECK(kvm_sendSas(sasCallback) == ERROR_SUCCESS);
		sasExpect(TRUE, type, raw, size);
		SAS_CHECK(sasCalls == 1 && sasWrites == 2);
	}
	value = 0;
	for (i = 0; i < 4; ++i)
	{
		sasReset();
		sasPut(REG_DWORD, &value, sizeof(value));
		if (i == 0) { sasFailOpen = 1; }
		else if (i <= 2) { sasFailQuery = i; }
		else { sasFailWrite = 1; }
		SAS_CHECK(kvm_sendSas(sasCallback) == ERROR_ACCESS_DENIED);
		sasExpect(TRUE, REG_DWORD, &value, sizeof(value));
		SAS_CHECK(sasCalls == 0);
		SAS_CHECK(sasReports == 1);
	}
	for (i = 0; i < 3; ++i)
	{
		sasReset();
		sasPut(REG_DWORD, &value, sizeof(value));
		if (i == 0) { sasFailWrite = 2; }
		else if (i == 1) { sasFailQuery = 3; }
		else { sasAbsent(); sasFailDelete = 1; }
		SAS_CHECK(kvm_sendSas(sasCallback) == ERROR_ACCESS_DENIED);
		value = 3;
		sasExpect(TRUE, REG_DWORD, &value, sizeof(value));
		SAS_CHECK(sasCalls == 1);
		SAS_CHECK(sasReports == 1);
		SAS_CHECK(strstr(sasLastReport, i == 1 ? "check policy before restoration" : "restore policy") != NULL);
		value = 0;
	}
	for (i = 1; i <= 3; ++i)
	{
		sasReset();
		sasPut(REG_DWORD, &value, sizeof(value));
		sasExternalChange = i;
		SAS_CHECK(kvm_sendSas(sasCallback) == ERROR_REVISION_MISMATCH);
		SAS_CHECK(sasCalls == 1 && sasWrites == 1 && sasDeletes == 0);
		SAS_CHECK(sasReports == 1 && strstr(sasLastReport, "external change conflict") != NULL);
		if (i == 1)
		{
			DWORD changed = 2;
			sasExpect(TRUE, REG_DWORD, &changed, sizeof(changed));
		}
		else if (i == 2) { sasExpect(FALSE, 0, NULL, 0); }
		else { sasExpect(TRUE, REG_BINARY, external, sizeof(external)); }
	}

	sasReset();
	sasAbsent();
	sasBlockCallback = 1;
	first = CreateThread(NULL, 0, sasThread, NULL, 0, NULL);
	SAS_CHECK(first != NULL);
	SAS_CHECK(WaitForSingleObject(sasEntered, 10000) == WAIT_OBJECT_0);
	sasMutexSecurity();
	second = CreateThread(NULL, 0, sasThread, (LPVOID)1, 0, NULL);
	SAS_CHECK(second != NULL);
	SAS_CHECK(WaitForSingleObject(sasSecondStarted, 10000) == WAIT_OBJECT_0);
	SAS_CHECK(WaitForSingleObject(second, 200) == WAIT_TIMEOUT);
	SAS_CHECK(InterlockedCompareExchange(&sasCalls, 0, 0) == 1);
	SAS_CHECK(SetEvent(sasContinue));
	SAS_CHECK(WaitForSingleObject(first, 10000) == WAIT_OBJECT_0);
	SAS_CHECK(WaitForSingleObject(second, 10000) == WAIT_OBJECT_0);
	SAS_CHECK(GetExitCodeThread(first, &exitCode) && exitCode == ERROR_SUCCESS);
	SAS_CHECK(GetExitCodeThread(second, &exitCode) && exitCode == ERROR_SUCCESS);
	SAS_CHECK(sasCalls == 2 && sasWrites == 2 && sasDeletes == 2);
	sasExpect(FALSE, 0, NULL, 0);
	SAS_CHECK(CloseHandle(first));
	SAS_CHECK(CloseHandle(second));
	SAS_CHECK(CloseHandle(sasEntered));
	SAS_CHECK(CloseHandle(sasContinue));
	SAS_CHECK(CloseHandle(sasSecondStarted));
	sasCleanup();
	puts("sas PASS");
	return 0;
}
#endif

#ifdef KVM_NATIVE_RELAY
#include <winsock2.h>
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <limits.h>
#include <stdarg.h>
#include "meshcore/KVM/Windows/kvm.h"
#include "meshcore/meshdefines.h"
#include "microstack/ILibParsers.h"
#include "microstack/ILibProcessPipe.h"
#include "microstack/ILibRemoteLogging.h"

#define RELAY_CHECK(value) do { if (!(value)) { fprintf(stderr, "relay assertion: %s:%d: %s\n", __FILE__, __LINE__, #value); exit(1); } } while (0)
typedef struct RelayTestChild
{
	void (*onExit)(ILibProcessPipe_Process, int, void *);
	void (*onOut)(ILibProcessPipe_Process, char *, size_t, size_t *, void *);
	void (*onErr)(ILibProcessPipe_Process, char *, size_t, size_t *, void *);
	void *user;
	int killed;
} RelayTestChild;
static RelayTestChild relayChildren[32];
static int relaySpawns, relayFailSpawn, relayCloses, relayWrites, relayWriteLength, relayKills;
static int relayDelays[16], relayDelayCount, relayLogLength, relayThreadFails;
static void *relayTimerUser;
static void (*relayTimerCallback)(void *);
static void (*relayTimerDestroy)(void *);
static void *relayChain;
#define gILibChain relayChain
static LONG ThreadRunning;
static HANDLE kvmthread;
static int g_shutdown = 999, g_restartcount, g_slavekvm, kvmConsoleMode;
static int gProcessTSID, gRemoteMouseRenderDefault;
#define g_ILibCrashDump_path relayCrashDumpPath
static char *g_ILibCrashDump_path;
static ILibProcessPipe_SpawnTypes gProcessSpawnType;
static ILibProcessPipe_Process gChildProcess;
#pragma pack(push, 1)
typedef struct KVMDebugLog
{
	unsigned short length;
	unsigned short logType;
	unsigned short logFlags;
	char logData[];
} KVMDebugLog;
#pragma pack(pop)

static ILibProcessPipe_Process relaySpawn(void *manager, char *path, char **arguments, ILibProcessPipe_SpawnTypes type, void *session, int extra)
{
	UNREFERENCED_PARAMETER(manager); UNREFERENCED_PARAMETER(path); UNREFERENCED_PARAMETER(arguments);
	UNREFERENCED_PARAMETER(type); UNREFERENCED_PARAMETER(session); UNREFERENCED_PARAMETER(extra);
	RELAY_CHECK(relaySpawns < 32);
	++relaySpawns;
	return relayFailSpawn ? NULL : (ILibProcessPipe_Process)&relayChildren[relaySpawns - 1];
}
static void relayHandlers(ILibProcessPipe_Process child, int bufferSize, void (*onExit)(ILibProcessPipe_Process, int, void *), void (*onOut)(ILibProcessPipe_Process, char *, size_t, size_t *, void *), void (*onErr)(ILibProcessPipe_Process, char *, size_t, size_t *, void *), void *onSend, void *user)
{
	RelayTestChild *p = (RelayTestChild *)child;
	UNREFERENCED_PARAMETER(bufferSize); UNREFERENCED_PARAMETER(onSend);
	RELAY_CHECK(p != NULL);
	p->onExit = onExit; p->onOut = onOut; p->onErr = onErr; p->user = user;
}
static int relayPID(ILibProcessPipe_Process child)
{
	RELAY_CHECK(child != NULL);
	return 100;
}
static void relayMetadata(ILibProcessPipe_Process child, char *metadata)
{
	RELAY_CHECK(child != NULL && metadata != NULL);
}
static void relayKill(ILibProcessPipe_Process child)
{
	RelayTestChild *p = (RelayTestChild *)child;
	RELAY_CHECK(p != NULL && !p->killed);
	p->killed = 1;
	++relayKills;
}
static void relayAddTimer(void *timer, void *user, int delay, void (*callback)(void *), void (*destroy)(void *))
{
	UNREFERENCED_PARAMETER(timer);
	RELAY_CHECK(relayTimerUser == NULL && relayDelayCount < 16);
	relayDelays[relayDelayCount++] = delay;
	relayTimerUser = user; relayTimerCallback = callback; relayTimerDestroy = destroy;
}
static void relayRemoveTimer(void *timer, void *user)
{
	void (*destroy)(void *) = relayTimerDestroy;
	UNREFERENCED_PARAMETER(timer);
	if (relayTimerUser != user) { return; }
	relayTimerUser = NULL; relayTimerCallback = NULL; relayTimerDestroy = NULL;
	destroy(user);
}
static void relayFireTimer(void)
{
	void *user = relayTimerUser;
	void (*callback)(void *) = relayTimerCallback;
	RELAY_CHECK(user != NULL && callback != NULL);
	relayTimerUser = NULL; relayTimerCallback = NULL; relayTimerDestroy = NULL;
	callback(user);
}
static void relayExit(RelayTestChild *child)
{
	void *user = child->user;
	RELAY_CHECK(user != NULL);
	child->user = NULL;
	child->onExit((ILibProcessPipe_Process)child, 1, user);
}
static ILibTransport_DoneState relayWrite(char *data, int length, void *reserved)
{
	UNREFERENCED_PARAMETER(reserved);
	if (data == NULL) { ++relayCloses; }
	else { ++relayWrites; relayWriteLength = length; }
	return ILibTransport_DoneState_COMPLETE;
}
static void relayLog(void *logger, int module, int flags, const char *format, ...)
{
	va_list args;
	char output[128];
	UNREFERENCED_PARAMETER(logger); UNREFERENCED_PARAMETER(module); UNREFERENCED_PARAMETER(flags);
	va_start(args, format);
	relayLogLength = vsnprintf(output, sizeof(output), format, args);
	va_end(args);
}
static DWORD WINAPI kvm_console_mainloop(LPVOID parameters)
{
	UNREFERENCED_PARAMETER(parameters);
	return 0;
}
static HANDLE WINAPI relayCreateThread(LPSECURITY_ATTRIBUTES attributes, SIZE_T stack, LPTHREAD_START_ROUTINE entry, LPVOID user, DWORD flags, LPDWORD id)
{
	UNREFERENCED_PARAMETER(attributes); UNREFERENCED_PARAMETER(stack); UNREFERENCED_PARAMETER(entry);
	UNREFERENCED_PARAMETER(user); UNREFERENCED_PARAMETER(flags); UNREFERENCED_PARAMETER(id);
	RELAY_CHECK(relayThreadFails);
	return NULL;
}
static int relayFeedData(char *buffer, int length, ILibKVM_WriteHandler writer, void *reserved)
{
	UNREFERENCED_PARAMETER(buffer); UNREFERENCED_PARAMETER(length);
	UNREFERENCED_PARAMETER(writer); UNREFERENCED_PARAMETER(reserved);
	return 0;
}
int kvm_relay_restart(int, void *, char *, ILibKVM_WriteHandler, void *);
#define kvm_relay_feeddata relayFeedData
#undef ILibProcessPipe_Manager_SpawnProcessEx3
#define ILibProcessPipe_Manager_SpawnProcessEx3 relaySpawn
#define ILibProcessPipe_Process_AddHandlers relayHandlers
#define ILibProcessPipe_Process_GetPID relayPID
#define ILibProcessPipe_Process_ResetMetadata relayMetadata
#define ILibProcessPipe_Process_SoftKill relayKill
#undef ILibLifeTime_AddEx
#define ILibLifeTime_AddEx relayAddTimer
#define ILibLifeTime_Remove relayRemoveTimer
#undef ILibGetBaseTimer
#define ILibGetBaseTimer(chain) (chain)
#undef ILibChainGetLogger
#define ILibChainGetLogger(chain) (chain)
#undef ILibRemoteLogging_printf
#define ILibRemoteLogging_printf relayLog
#define ILibMemory_Allocate(size, extra, a, b) calloc(1, (size) + (extra))
#define ILibMemory_Free free
#define CreateThread relayCreateThread
#define KVMDEBUG(...)
#define KVMDEBUG2(...)
// Generated from the production relay/setup/cleanup region without rewriting its bodies.
#include "kvm-relay-production.inc"

static void relayReset(void)
{
	RELAY_CHECK(kvmRelaySession == NULL && relayTimerUser == NULL && gChildProcess == NULL);
	memset(relayChildren, 0, sizeof(relayChildren));
	relaySpawns = relayFailSpawn = relayCloses = relayWrites = relayKills = relayDelayCount = 0;
	relayThreadFails = 0;
	ThreadRunning = 0;
}
static RelayTestChild *relayStart(void)
{
	RELAY_CHECK(kvm_relay_setup("test-agent.exe", (void *)1, relayWrite, NULL, -1) == 1);
	RELAY_CHECK(gChildProcess != NULL);
	return (RelayTestChild *)gChildProcess;
}
int test_retry(void)
{
	int i;
	RelayTestChild *child, *next;
	relayReset();
	relayFailSpawn = 1;
	RELAY_CHECK(kvm_relay_setup("test-agent.exe", (void *)1, relayWrite, NULL, -1) == 0);
	RELAY_CHECK(relaySpawns == 1 && relayDelayCount == 0 && relayCloses == 0);
	relayReset();
	child = relayStart();
	relayExit(child);
	relayFailSpawn = 1;
	for (i = 0; i < 4; ++i)
	{
		RELAY_CHECK(relayDelays[i] == (500 << i));
		relayFireTimer();
	}
	RELAY_CHECK(relaySpawns == 5 && relayDelayCount == 4 && relayCloses == 1 && kvmRelaySession == NULL);
	relayFailSpawn = 0;
	child = relayStart();
	RELAY_CHECK(g_restartcount == 0);
	relayExit(child);
	RELAY_CHECK(relayDelays[4] == 500);
	kvm_cleanup();
	RELAY_CHECK(relayTimerUser == NULL && kvmRelaySession == NULL);
	relayReset();
	child = relayStart();
	kvm_cleanup();
	next = relayStart();
	relayExit(child);
	RELAY_CHECK(gChildProcess == (ILibProcessPipe_Process)next && relayDelayCount == 0 && relayCloses == 0);
	kvm_cleanup();
	relayExit(next);
	RELAY_CHECK(relayKills == 2);
	relayReset();
	child = relayStart();
	for (i = 0; i < 4; ++i)
	{
		relayExit(child);
		RELAY_CHECK(relayDelays[i] == (500 << i));
		relayFireTimer();
		child = (RelayTestChild *)gChildProcess;
	}
	relayExit(child);
	RELAY_CHECK(relaySpawns == 5 && relayCloses == 1 && relayTimerUser == NULL);
	relayReset();
	relayThreadFails = 1;
	RELAY_CHECK(kvm_relay_setup("test-agent.exe", NULL, relayWrite, NULL, -1) == 0);
	RELAY_CHECK(ThreadRunning == 0);
	puts("retry PASS");
	return 0;
}
static void relayHeader(char *buffer, unsigned short command, unsigned short length, unsigned int payload)
{
	command = htons(command); length = htons(length); payload = htonl(payload);
	memcpy(buffer, &command, 2); memcpy(buffer + 2, &length, 2); memcpy(buffer + 4, &payload, 4);
}
static size_t relayOutput(RelayTestChild *child, char *buffer, size_t length)
{
	size_t consumed = (size_t)-1;
	child->onOut((ILibProcessPipe_Process)child, buffer, length, &consumed, child->user);
	return consumed;
}
int test_frames(void)
{
	char buffer[16], logBytes[9];
	char *maximum;
	size_t consumed;
	int i;
	RelayTestChild *child;
	relayReset();
	child = relayStart();
	relayHeader(buffer, MNG_KVM_REFRESH, 4, 0);
	for (i = 0; i < 4; ++i) { RELAY_CHECK(relayOutput(child, buffer, i) == 0); }
	RELAY_CHECK(relayOutput(child, buffer, 4) == 4 && relayWrites == 1);
	memcpy(buffer + 4, buffer, 4);
	RELAY_CHECK(relayOutput(child, buffer, 8) == 4);
	RELAY_CHECK(relayOutput(child, buffer + 4, 4) == 4);
	relayHeader(buffer, MNG_JUMBO, 8, 8);
	for (i = 4; i < 16; ++i) { RELAY_CHECK(relayOutput(child, buffer, i) == 0); }
	RELAY_CHECK(relayOutput(child, buffer, 16) == 16);
	relayHeader(buffer, MNG_JUMBO, 8, 0);
	RELAY_CHECK(relayOutput(child, buffer, 8) == 8);
	maximum = (char *)malloc(KVM_MAX_RELAY_FRAME);
	RELAY_CHECK(maximum != NULL);
	relayHeader(maximum, MNG_KVM_REFRESH, 65535, 0);
	RELAY_CHECK(relayOutput(child, maximum, 65534) == 0);
	RELAY_CHECK(relayOutput(child, maximum, 65535) == 65535);
	relayHeader(maximum, MNG_JUMBO, 8, KVM_MAX_RELAY_FRAME - 8);
	RELAY_CHECK(relayOutput(child, maximum, KVM_MAX_RELAY_FRAME - 1) == 0);
	RELAY_CHECK(relayOutput(child, maximum, KVM_MAX_RELAY_FRAME) == KVM_MAX_RELAY_FRAME);
	RELAY_CHECK(relayWriteLength == KVM_MAX_RELAY_FRAME);
	free(maximum);
	memset(logBytes, 'x', sizeof(logBytes));
	((KVMDebugLog *)logBytes)->length = sizeof(logBytes);
	((KVMDebugLog *)logBytes)->logFlags = 1;
	for (i = 0; i < sizeof(logBytes); ++i)
	{
		child->onErr((ILibProcessPipe_Process)child, logBytes, i, &consumed, child->user);
		RELAY_CHECK(consumed == 0);
	}
	child->onErr((ILibProcessPipe_Process)child, logBytes, sizeof(logBytes), &consumed, child->user);
	RELAY_CHECK(consumed == sizeof(logBytes) && relayLogLength == 3);
	kvm_cleanup(); relayExit(child);
	for (i = 0; i < 7; ++i)
	{
		relayReset(); child = relayStart();
		if (i < 4) { relayHeader(buffer, MNG_KVM_REFRESH, (unsigned short)i, 0); }
		else { relayHeader(buffer, MNG_JUMBO, i == 4 ? 4 : 8, i == 5 ? KVM_MAX_RELAY_FRAME - 7 : 0xFFFFFFFFU); }
		RELAY_CHECK(relayOutput(child, buffer, 8) == 8);
		RELAY_CHECK(relayCloses == 1 && relayKills == 1 && relayWrites == 0);
		RELAY_CHECK(relayOutput(child, buffer, 8) == 8 && relayCloses == 1);
		relayExit(child);
		RELAY_CHECK(relayTimerUser == NULL);
	}
	for (i = 0; i < sizeof(KVMDebugLog); ++i)
	{
		relayReset(); child = relayStart();
		((KVMDebugLog *)logBytes)->length = (unsigned short)i;
		child->onErr((ILibProcessPipe_Process)child, logBytes, sizeof(logBytes), &consumed, child->user);
		RELAY_CHECK(consumed == sizeof(logBytes) && relayCloses == 1 && relayKills == 1);
		relayExit(child);
	}
	puts("frames PASS");
	return 0;
}
#endif

#ifdef KVM_NATIVE_RENDER
#include <winsock2.h>
#include <windows.h>
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <math.h>
#include "meshcore/KVM/Windows/kvm.h"
#include "meshcore/KVM/Windows/tile.h"
#include "meshcore/KVM/Windows/input.h"
#include "meshcore/KVM/kvm_input_bounds.h"
#include "meshcore/meshdefines.h"
#include "microstack/ILibProcessPipe.h"
#include "microstack/ILibRemoteLogging.h"

#define RENDER_CHECK(x) do { if (!(x)) { fprintf(stderr, "render assertion: %s:%d: %s\n", __FILE__, __LINE__, #x); exit(1); } } while (0)
static int failStage, queueCount, cursorCount, gdiCount, transitions, ownershipChecks, inputCalls, touchCalls, logCalls;
static int holdStage, initFails;
static HANDLE stageEntered, stageRelease;
static DWORD expectedOwner;
char *ILibCriticalLog(const char *msg, const char *file, int line, int user1, int user2)
{
	fprintf(stderr, "production critical log: %s:%d (%d,%d) %s\n", file, line, user1, user2, msg == NULL ? "" : msg);
	return "";
}
static void renderAssert(void) { RENDER_CHECK(GetCurrentThreadId() == expectedOwner); ++ownershipChecks; }
static int renderStage(int stage)
{
	renderAssert();
	if (stage == holdStage) { SetEvent(stageEntered); WaitForSingleObject(stageRelease, INFINITE); }
	return stage == failStage;
}
typedef struct TestNode { struct TestNode *next; void *value; } TestNode;
typedef struct TestQueue { TestNode *first, *last; } TestQueue;
static void *renderQueueCreate(void) { ++queueCount; return calloc(1, sizeof(TestQueue)); }
static void renderQueuePut(void *q, void *value)
{
	TestQueue *queue = q;
	TestNode *node = calloc(1, sizeof(TestNode));
	node->value = value;
	if (queue->last != NULL) { queue->last->next = node; } else { queue->first = node; }
	queue->last = node;
}
static void *renderQueueGet(void *q)
{
	TestQueue *queue = q;
	TestNode *node;
	void *value;
	if (queue == NULL || queue->first == NULL) { return NULL; }
	node = queue->first;
	value = node->value;
	queue->first = node->next;
	if (queue->first == NULL) { queue->last = NULL; }
	free(node);
	return value;
}
static void renderQueueDestroy(void *q) { RENDER_CHECK(q != NULL && ((TestQueue *)q)->first == NULL); --queueCount; free(q); }
#undef ILibQueue_Create
#undef ILibQueue_EnQueue
#undef ILibQueue_DeQueue
#undef ILibQueue_Destroy
#define ILibQueue_Create renderQueueCreate
#define ILibQueue_EnQueue renderQueuePut
#define ILibQueue_DeQueue renderQueueGet
#define ILibQueue_Destroy renderQueueDestroy
#undef ILibMemory_Allocate
#undef ILibMemory_Free
#undef ILibMemory_Size
#define ILibMemory_Allocate(size, extra, a, b) calloc(1, (size) + (extra))
#define ILibMemory_Free free
#define ILibMemory_Size(p) 5
#undef ILibRemoteLogging_printf
#define ILibRemoteLogging_printf(...) (++logCalls)
#define ILibRemoteLogging_Create(c) ((void *)1)
#define ILibRemoteLogging_Destroy(c) ((void)0)
#define ILibRemoteLogging_SetRawForward(...) ((void)0)
#define ILibChainGetLogger(c) NULL
#define ILibGetUptime() ((long long)GetTickCount64())
#define KVMDEBUG(...)
#define KVMDEBUG2(...)
#define KVM_LIFECYCLE_STAGE(s) renderStage(s)
#define KVM_ASSERT_RENDER() renderAssert()
static void *renderChain;
#define gILibChain renderChain
int gRemoteMouseRenderDefault, gRemoteMouseMoved, gCurrentCursor;

#include "kvm-render-globals.inc"
static void CheckDesktopSwitch(int checkres, ILibKVM_WriteHandler writer, void *reserved)
{
	renderAssert();
	if (checkres)
	{
		SCREEN_WIDTH = (++transitions % 2) ? 64 : 96;
		SCREEN_HEIGHT = 64;
		kvm_server_SetResolution(writer, reserved);
	}
}
static void kvm_send_display_list(ILibKVM_WriteHandler writer, void *reserved) { renderAssert(); }
static UINT WINAPI renderSendInput(UINT count, LPINPUT input, int size) { ++inputCalls; return count; }
#define SendInput renderSendInput
uint64_t gMouseInputTime;
#include "kvm-mouse-production.inc"
#undef SendInput
static BOOL WINAPI renderTouch(UINT32 count, const POINTER_TOUCH_INFO *contacts) { ++touchCalls; SetLastError(ERROR_ACCESS_DENIED); return FALSE; }
static BOOL (WINAPI *g_TouchInjectionCall)(UINT32, const POINTER_TOUCH_INFO *) = renderTouch;
static int g_TouchLoadLibraryState = 1;
#include "kvm-touch-production.inc"
void KeyAction(unsigned char keycode, int up) {}
void KeyActionUnicode(WORD unicode, int up) {}
int TouchInit(void) { return 1; }
void set_tile_compression(int type, int level) { renderAssert(); }
void KVM_InitMouseCursors(void *queue) { renderAssert(); ++cursorCount; }
void KVM_UnInitMouseCursors(void) { renderAssert(); --cursorCount; }
short initialize_gdiplus(void)
{
	renderAssert(); ++gdiCount;
	TILE_WIDTH = TILE_HEIGHT = 32;
	SCREEN_WIDTH = VSCREEN_WIDTH = SCREEN_HEIGHT = VSCREEN_HEIGHT = 64;
	SCALING_FACTOR = SCALING_FACTOR_NEW = 1024;
	FRAME_RATE_TIMER = 0;
	return !initFails;
}
void teardown_gdiplus(void) { renderAssert(); --gdiCount; }
BITMAPINFO get_bmp_info(int width, int height) { BITMAPINFO info = {0}; renderAssert(); return info; }
int get_tile_at(int x, int y, void **buffer, long long *size, void *desktop, int row, int col)
{
	renderAssert(); *buffer = NULL; return 1;
}
int get_desktop_buffer(void **buffer, long long *size, long *mouse)
{
	renderAssert();
	*buffer = calloc(1, 1); *size = 1;
	if (transitions >= 30) { g_shutdown = 1; }
	return 0;
}
static DWORD WINAPI kvm_ctrlaltdel(LPVOID p) { return 0; }
#define ILibProcessPipe_Process_WriteStdIn(...) ((void)0)
#include "kvm-input-production.inc"
#include "kvm-resolution-production.inc"
static DWORD WINAPI kvm_mainloopinput(LPVOID p)
{
	void **parameters = p;
	char refresh[] = {0, MNG_KVM_REFRESH, 0, 4};
	char scale[] = {0, MNG_KVM_COMPRESSION, 0, 8, 1, 50, 2, 0};
	char display[] = {0, MNG_KVM_SET_DISPLAY, 0, 6, 0, 1};
	while (!g_shutdown)
	{
		kvm_server_inputdata(refresh, sizeof(refresh), parameters[0], parameters[1]);
		kvm_server_inputdata(scale, sizeof(scale), parameters[0], parameters[1]);
		kvm_server_inputdata(display, sizeof(display), parameters[0], parameters[1]);
		Sleep(1);
	}
	return 0;
}
#include "kvm-render-production.inc"
static ILibTransport_DoneState renderWrite(char *buffer, int len, void *reserved) { renderAssert(); return ILibTransport_DoneState_COMPLETE; }
static void *renderParameters(void)
{
	void **p = calloc(4, sizeof(void *));
	p[0] = renderWrite;
	return p;
}
static DWORD WINAPI renderRun(LPVOID p)
{
	expectedOwner = GetCurrentThreadId();
	return kvm_server_mainloop_ex(p);
}
static void renderClean(void)
{
	RENDER_CHECK(ThreadRunning == 0 && tileInfo == NULL && kvmInputQueue == NULL && gPendingPackets == NULL);
	RENDER_CHECK(queueCount == 0 && cursorCount == 0 && gdiCount == 0);
}
int test_init(void)
{
	int stage;
	HANDLE thread;
	kvmConsoleMode = 0;
	for (stage = 1; stage <= 6; ++stage)
	{
		expectedOwner = GetCurrentThreadId(); failStage = stage;
		kvm_server_mainloop_ex(renderParameters()); renderClean();
		failStage = 0; transitions = 0;
		kvm_server_mainloop_ex(renderParameters()); renderClean();
	}
	initFails = 1; expectedOwner = GetCurrentThreadId();
	kvm_server_mainloop_ex(renderParameters()); renderClean(); initFails = 0;
	stageEntered = CreateEvent(NULL, TRUE, FALSE, NULL);
	stageRelease = CreateEvent(NULL, TRUE, FALSE, NULL);
	holdStage = failStage = 1;
	thread = CreateThread(NULL, 0, renderRun, renderParameters(), 0, NULL);
	RENDER_CHECK(WaitForSingleObject(stageEntered, 5000) == WAIT_OBJECT_0);
	kvm_server_mainloop_ex(renderParameters());
	RENDER_CHECK(ThreadRunning == 1 && queueCount == 2);
	SetEvent(stageRelease);
	RENDER_CHECK(WaitForSingleObject(thread, 5000) == WAIT_OBJECT_0);
	CloseHandle(thread); CloseHandle(stageEntered); CloseHandle(stageRelease);
	holdStage = failStage = 0; renderClean();
	expectedOwner = GetCurrentThreadId(); transitions = 0;
	kvm_server_mainloop_ex(renderParameters()); renderClean();
	puts("init PASS"); return 0;
}
int test_ownership(void)
{
	failStage = 0; transitions = ownershipChecks = 0; kvmConsoleMode = 0;
	expectedOwner = GetCurrentThreadId();
	kvm_server_mainloop_ex(renderParameters()); renderClean();
	RENDER_CHECK(transitions == 30 && ownershipChecks > 30);
	puts("ownership PASS"); return 0;
}
int test_input(void)
{
	char mouse[] = {0, MNG_KVM_MOUSE, 0, 10, 0, 0, 0, 10, 0, 10};
	char touch[] = {0, MNG_KVM_TOUCH, 0, 14, 1, 0, 0, 1, 0, 0, 0, 10, 0, 10};
	char record[9] = {0};
	expectedOwner = GetCurrentThreadId(); inputCalls = touchCalls = logCalls = 0;
	SCREEN_WIDTH = SCREEN_HEIGHT = VSCREEN_WIDTH = VSCREEN_HEIGHT = 64; SCALING_FACTOR = 0;
	kvm_server_executeinput(mouse, sizeof(mouse), renderWrite, NULL);
	kvm_server_executeinput(touch, sizeof(touch), renderWrite, NULL);
	RENDER_CHECK(inputCalls == 0 && touchCalls == 0);
	SCALING_FACTOR = 1024; VSCREEN_WIDTH = 0;
	kvm_server_executeinput(mouse, sizeof(mouse), renderWrite, NULL);
	RENDER_CHECK(inputCalls == 0);
	VSCREEN_WIDTH = 64;
	kvm_server_executeinput(mouse, sizeof(mouse), renderWrite, NULL);
	RENDER_CHECK(inputCalls == 1);
	mouse[5] = (char)0x80;
	kvm_server_executeinput(mouse, sizeof(mouse), renderWrite, NULL);
	RENDER_CHECK(inputCalls == 1);
	mouse[5] = MOUSEEVENTF_LEFTDOWN | MOUSEEVENTF_RIGHTDOWN;
	kvm_server_executeinput(mouse, sizeof(mouse), renderWrite, NULL);
	RENDER_CHECK(inputCalls == 2);
	RENDER_CHECK(TouchAction2(record, 8, 1024) == 0 && TouchAction2(record, 9, 0) == 0 && touchCalls == 0);
	RENDER_CHECK(TouchAction2(record, 9, 1024) == 1 && touchCalls == 1);
	RENDER_CHECK(TouchAction1(0, POINTER_FLAG_DOWN, 1, 1) == 1 && touchCalls == 2 && logCalls >= 2);
	puts("input PASS"); return 0;
}
#endif

#ifdef KVM_NATIVE_MAIN
#include <stdio.h>
#include <string.h>
int test_sas(void);
int test_retry(void);
int test_frames(void);
int test_init(void);
int test_ownership(void);
int test_input(void);
int main(int argc, char **argv)
{
	const char *which = argc > 1 ? argv[1] : "All";
	int all = strcmp(which, "All") == 0;
	if (all || strcmp(which, "Retry") == 0) { if (test_retry()) { return 1; } }
	if (all || strcmp(which, "Init") == 0) { if (test_init()) { return 1; } }
	if (all || strcmp(which, "Ownership") == 0) { if (test_ownership()) { return 1; } }
	if (all || strcmp(which, "Frames") == 0) { if (test_frames()) { return 1; } }
	if (all || strcmp(which, "Input") == 0) { if (test_input()) { return 1; } }
	if (all || strcmp(which, "Sas") == 0) { if (test_sas()) { return 1; } }
	return 0;
}
#endif

#ifdef KVM_NATIVE_MASTER
#include <winsock2.h>
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <limits.h>
#include "meshcore/KVM/Windows/kvm.h"
#include "meshcore/meshdefines.h"
#include "microstack/ILibParsers.h"
#include "microstack/ILibProcessPipe.h"
#include "microstack/ILibRemoteLogging.h"

static LONG ThreadRunning;
static HANDLE kvmthread;
static int g_shutdown = 999, g_restartcount, g_slavekvm, kvmConsoleMode;
static int gProcessTSID, gRemoteMouseRenderDefault;
static ILibProcessPipe_SpawnTypes gProcessSpawnType;
static ILibProcessPipe_Process gChildProcess;
#pragma pack(push, 1)
typedef struct KVMDebugLog
{
	unsigned short length;
	unsigned short logType;
	unsigned short logFlags;
	char logData[];
} KVMDebugLog;
#pragma pack(pop)
static void *masterManager;
static char *masterExecutable;
static HANDLE masterProcess;
static int masterExited, masterPicture, masterStopping, masterFailure, masterCycle;
static DWORD masterHandles[3], masterPID, masterSession;
static ULONGLONG masterStarted, masterStopStarted;
static int masterPollToken;
static ILibProcessPipe_Process_ExitHandler masterExitHandler;

// Observe the real exit callback; registration, process creation and timers remain production implementations.
static void masterObserveExit(ILibProcessPipe_Process child, int code, void *user)
{
	masterExitHandler(child, code, user);
	masterExited = 1;
}
static void masterObserveHandlers(ILibProcessPipe_Process child, int size, ILibProcessPipe_Process_ExitHandler onExit, ILibProcessPipe_Process_OutputHandler onOut, ILibProcessPipe_Process_OutputHandler onErr, ILibProcessPipe_Process_SendOKHandler onSend, void *user)
{
	masterExitHandler = onExit;
	ILibProcessPipe_Process_AddHandlers(child, size, masterObserveExit, onOut, onErr, onSend, user);
}
static DWORD WINAPI kvm_console_mainloop(LPVOID parameters)
{
	UNREFERENCED_PARAMETER(parameters);
	fprintf(stderr, "master test must never enter the console path\n");
	ExitProcess(1);
	return 1;
}
int kvm_relay_feeddata(char *buffer, int length, ILibKVM_WriteHandler writer, void *reserved)
{
	UNREFERENCED_PARAMETER(writer); UNREFERENCED_PARAMETER(reserved);
	if (gChildProcess == NULL) { return 0; }
	return ILibProcessPipe_Process_WriteStdIn(gChildProcess, buffer, length, ILibTransport_MemoryOwnership_USER) == ILibTransport_DoneState_ERROR ? 0 : length;
}
int kvm_relay_restart(int, void *, char *, ILibKVM_WriteHandler, void *);
#define ILibProcessPipe_Process_AddHandlers masterObserveHandlers
#define KVMDEBUG(...)
#define KVMDEBUG2(...)
#include "kvm-relay-production.inc"
#undef ILibProcessPipe_Process_AddHandlers

static void masterFail(const char *reason)
{
	if (!masterFailure) { fprintf(stderr, "master BLOCKED/FAIL cycle=%d pid=%lu: %s\n", masterCycle, masterPID, reason); }
	masterFailure = 1;
	if (!masterStopping)
	{
		masterStopping = 1;
		masterStopStarted = GetTickCount64();
		kvm_cleanup();
	}
}
static ILibTransport_DoneState masterWrite(char *data, int length, void *reserved)
{
	unsigned short command;
	UNREFERENCED_PARAMETER(reserved);
	if (data == NULL)
	{
		masterFail("capture session closed before a complete picture");
		return ILibTransport_DoneState_COMPLETE;
	}
	if (length < 4) { masterFail("short forwarded frame"); return ILibTransport_DoneState_ERROR; }
	memcpy(&command, data, 2);
	command = ntohs(command);
	if (command == MNG_JUMBO && length >= 12)
	{
		memcpy(&command, data + 8, 2);
		command = ntohs(command);
	}
	if (command == MNG_KVM_PICTURE) { masterPicture = 1; }
	return ILibTransport_DoneState_COMPLETE;
}
static int masterBegin(void)
{
	char unpause[5] = { 0, MNG_KVM_PAUSE, 0, 5, 0 };
	char expected[64];
	char *metadata;
	masterExited = masterPicture = masterStopping = 0;
	masterStarted = GetTickCount64();
	if (!kvm_relay_setup(masterExecutable, masterManager, masterWrite, NULL, (int)masterSession))
	{
		masterFail("real child spawn failed; interactive user token/desktop required");
		return 0;
	}
	masterPID = ILibProcessPipe_Process_GetPID(gChildProcess);
	masterProcess = OpenProcess(SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, masterPID);
	metadata = ILibProcessPipe_Process_GetMetadata(gChildProcess);
	sprintf_s(expected, sizeof(expected), "Child KVM (pid: %lu) [EXIT]", masterPID);
	if (!masterProcess || !metadata || strcmp(metadata, expected) != 0)
	{
		masterFail("child PID handle or production metadata missing");
		return 0;
	}
	printf("master cycle=%d pid=%lu metadata=%s\n", masterCycle, masterPID, metadata);
	if (kvm_relay_feeddata(unpause, sizeof(unpause), masterWrite, NULL) != sizeof(unpause))
	{
		masterFail("could not send real child unpause command");
		return 0;
	}
	return 1;
}
static void masterPoll(void *unused)
{
	DWORD count;
	ULONGLONG now = GetTickCount64();
	UNREFERENCED_PARAMETER(unused);
	if (!masterStopping)
	{
		if (masterExited || g_restartcount != 0) { masterFail("child exited or restarted during live capture"); }
		else if (now - masterStarted >= 500)
		{
			masterStopping = 1;
			masterStopStarted = now;
			kvm_cleanup();
		}
	}
	if (masterStopping)
	{
		if (masterExited && (masterProcess == NULL || WaitForSingleObject(masterProcess, 0) == WAIT_OBJECT_0))
		{
			// The real process-pipe exit dispatch has returned and destroyed its pipes before this timer runs.
			if (masterProcess != NULL) { CloseHandle(masterProcess); masterProcess = NULL; }
			if (masterFailure) { ILibStopChain(gILibChain); return; }
			if (masterCycle == 5 || masterCycle == 10 || masterCycle == 20)
			{
				if (!GetProcessHandleCount(GetCurrentProcess(), &count)) { masterFail("GetProcessHandleCount failed"); }
				else
				{
					masterHandles[masterCycle == 5 ? 0 : (masterCycle == 10 ? 1 : 2)] = count;
					printf("master handles cycle=%d count=%lu\n", masterCycle, count);
				}
			}
			if (masterCycle == 20 || masterFailure)
			{
				if (masterHandles[0] != masterHandles[1] || masterHandles[1] != masterHandles[2]) { masterFail("post-cleanup handle samples are not flat"); }
				ILibStopChain(gILibChain);
				return;
			}
			++masterCycle;
			masterBegin();
		}
		else if (now - masterStopStarted > 5000)
		{
			masterFail("child exit/pipe cleanup did not complete within 5 seconds");
			ILibStopChain(gILibChain);
			return;
		}
	}
	ILibLifeTime_AddEx(ILibGetBaseTimer(gILibChain), &masterPollToken, 50, masterPoll, NULL);
}
static void masterStart(void *unused)
{
	UNREFERENCED_PARAMETER(unused);
	masterBegin();
	masterPoll(NULL);
}
int main(int argc, char **argv)
{
	WSADATA sockets;
	void *chain;
	if (argc != 2) { fprintf(stderr, "usage: kvm-native-master.exe <real-agent.exe>\n"); return 1; }
	masterExecutable = argv[1];
	masterSession = WTSGetActiveConsoleSessionId();
	if (masterSession == 0xFFFFFFFF) { fprintf(stderr, "master BLOCKED: no active console session\n"); return 1; }
	if (WSAStartup(MAKEWORD(2, 2), &sockets) != 0) { return 1; }
	chain = ILibCreateChain();
	masterManager = ILibProcessPipe_Manager_Create(chain);
	if (masterManager == NULL) { fprintf(stderr, "master FAIL: no real pipe manager\n"); return 1; }
	ILibLifeTime_AddEx(ILibGetBaseTimer(chain), &masterPollToken, 0, masterStart, NULL);
	ILibStartChain(chain);
	if (masterProcess != NULL)
	{
		if (WaitForSingleObject(masterProcess, 5000) != WAIT_OBJECT_0) { masterFailure = 1; }
		CloseHandle(masterProcess);
	}
	WSACleanup();
	if (masterFailure || masterCycle != 20) { return 1; }
	puts("master cycles=20 PASS");
	return 0;
}
#endif
