/* Windows-only actual-call regression harness. The PowerShell runner extracts
 * the named production functions into generated .inc files beside this file.
 * No service registration or power action is performed by these cases.
 */
#define COBJMACROS
#include <windows.h>
#include <objidl.h>
#include <commctrl.h>
#include <shellscalingapi.h>
#include <stdint.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <assert.h>
#include "../../meshcore/meshinfo.h"

#define CHECK(expression) do { if (!(expression)) { fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #expression); return 1; } } while (0)
#define ILIBCRITICALEXIT(code) exit(code)
#include "service-native-base64.inc"

static int allocations, failAllocation;
static void *TestAllocate(size_t size)
{
	void *result = failAllocation ? NULL : malloc(size);
	if (result != NULL) { ++allocations; }
	return result;
}
static void TestFree(void *memory)
{
	if (memory != NULL) { --allocations; free(memory); }
}
static const char *missingSymbol;
static int failStartup;
static int __stdcall TestStartup(void **token, void *input, void *object)
{
	(void)input; (void)object;
	*token = NULL;
	return 1;
}
static FARPROC TestGetProcAddress(HMODULE module, LPCSTR name)
{
	if (missingSymbol != NULL && strcmp(name, missingSymbol) == 0) { return NULL; }
	if (failStartup && strcmp(name, "GdiplusStartup") == 0) { return (FARPROC)TestStartup; }
	return GetProcAddress(module, name);
}
static int failLibrary, libraryCalls, libraryReferences;
static HMODULE WINAPI TestLoadLibraryExW(LPCWSTR name, HANDLE file, DWORD flags)
{
	HMODULE module;
	++libraryCalls;
	if (failLibrary == libraryCalls) { return NULL; }
	module = LoadLibraryExW(name, file, flags);
	if (module != NULL) { ++libraryReferences; }
	return module;
}
static BOOL WINAPI TestFreeLibrary(HMODULE module)
{
	BOOL result = FreeLibrary(module);
	if (result) { --libraryReferences; }
	return result;
}
static COLORREF gBKCOLOR = RGB(0, 0, 0);
#define GDIP_RGB(color) RGB(GetBValue(color), GetGValue(color), GetRValue(color))
#define ILibMemory_SmartAllocate TestAllocate
#define ILibMemory_Free TestFree
#define GetProcAddress TestGetProcAddress
#define LoadLibraryExW TestLoadLibraryExW
#define FreeLibrary TestFreeLibrary
#include "service-native-utilities.inc"
#undef GetProcAddress
#undef LoadLibraryExW
#undef FreeLibrary
#undef ILibMemory_SmartAllocate
#undef ILibMemory_Free

/* These substitutes deliberately reject unrelated path-helper branches. */
typedef struct NativePathAgent { int configPathUsesCWD; } NativePathAgent;
#define MeshAgentHostContainer NativePathAgent
static char ILibScratchPad2[65536];
#define ILibMemory_CanaryOK(path) 0
#define ILibMemory_Extra(path) NULL
static int ILibString_LastIndexOf(char *text, size_t length, char *needle, int needleLength)
{
	(void)text; (void)length; (void)needle; (void)needleLength;
	assert(!"Unexpected non-extension path branch");
	return -1;
}
static char *ILibWideToUTF8(LPWSTR text, int length)
{
	(void)text; (void)length;
	assert(!"Unexpected current-directory path branch");
	return NULL;
}
static char *ILibString_Replace(char *text, size_t length, char *from, int fromLength, char *to, int toLength)
{
	(void)text; (void)length; (void)from; (void)fromLength; (void)to; (void)toLength;
	assert(!"Unexpected escaped path branch");
	return NULL;
}
#include "service-native-path.inc"
#undef MeshAgentHostContainer
#undef ILibMemory_CanaryOK
#undef ILibMemory_Extra

static int tokenFailure, lookupFailure, adjustFailure, actionFailure;
static int tokenOpens, tokenCloses, adjustments, shutdownCalls, capturedForce, capturedReboot;
static int restored;
static BOOL WINAPI TestOpenProcessToken(HANDLE process, DWORD access, PHANDLE token)
{
	(void)process; (void)access;
	if (tokenFailure) { return FALSE; }
	*token = (HANDLE)(uintptr_t)123;
	++tokenOpens;
	return TRUE;
}
static BOOL WINAPI TestLookupPrivilegeValue(LPCTSTR system, LPCTSTR name, PLUID luid)
{
	(void)system; (void)name;
	if (lookupFailure) { return FALSE; }
	luid->LowPart = 42; luid->HighPart = 0;
	return TRUE;
}
static BOOL WINAPI TestAdjustTokenPrivileges(HANDLE token, BOOL disable, PTOKEN_PRIVILEGES requested, DWORD size, PTOKEN_PRIVILEGES previous, PDWORD returned)
{
	(void)token; (void)disable; (void)size;
	++adjustments;
	if (previous != NULL)
	{
		if (adjustFailure == 1) { SetLastError(ERROR_ACCESS_DENIED); return FALSE; }
		previous->PrivilegeCount = 1;
		previous->Privileges[0].Luid.LowPart = 42;
		previous->Privileges[0].Luid.HighPart = 0;
		previous->Privileges[0].Attributes = SE_PRIVILEGE_ENABLED | SE_PRIVILEGE_ENABLED_BY_DEFAULT;
		*returned = sizeof(*previous);
		SetLastError(adjustFailure == 2 ? ERROR_NOT_ALL_ASSIGNED : ERROR_SUCCESS);
	}
	else
	{
		restored = requested->PrivilegeCount == 1 && requested->Privileges[0].Luid.LowPart == 42 &&
			requested->Privileges[0].Attributes == (SE_PRIVILEGE_ENABLED | SE_PRIVILEGE_ENABLED_BY_DEFAULT);
		SetLastError(ERROR_SUCCESS);
	}
	return TRUE;
}
static BOOL WINAPI TestCloseHandle(HANDLE token)
{
	assert(token == (HANDLE)(uintptr_t)123);
	++tokenCloses;
	return TRUE;
}
static BOOL WINAPI TestShutdown(LPTSTR machine, LPTSTR message, DWORD timeout, BOOL force, BOOL reboot)
{
	assert(machine == NULL && message == NULL && timeout == 30);
	++shutdownCalls; capturedForce = force; capturedReboot = reboot;
	return !actionFailure;
}
static BOOL WINAPI TestShutdownEx(LPTSTR machine, LPTSTR message, DWORD timeout, BOOL force, BOOL reboot, DWORD reason)
{
	(void)reason;
	return TestShutdown(machine, message, timeout, force, reboot);
}
static BOOL WINAPI TestExitWindows(UINT flags, DWORD reason)
{
	(void)flags; (void)reason; assert(!"Unexpected logoff"); return FALSE;
}
static BOOL WINAPI TestPowerState(BOOL suspend, BOOL force)
{
	(void)suspend; (void)force; assert(!"Unexpected sleep"); return FALSE;
}
#undef LookupPrivilegeValue
#undef InitiateSystemShutdown
#undef InitiateSystemShutdownEx
#define OpenProcessToken TestOpenProcessToken
#define LookupPrivilegeValue TestLookupPrivilegeValue
#define AdjustTokenPrivileges TestAdjustTokenPrivileges
#define CloseHandle TestCloseHandle
#define InitiateSystemShutdown TestShutdown
#define InitiateSystemShutdownEx TestShutdownEx
#define ExitWindowsEx TestExitWindows
#define SetSystemPowerState TestPowerState
#include "service-native-power.inc"
#undef MeshInfo_PowerState
#define MeshInfo_PowerState MeshInfo_PowerState_MinCore
#define _MINCORE
#include "service-native-power.inc"
#undef _MINCORE
#undef MeshInfo_PowerState
#undef OpenProcessToken
#undef LookupPrivilegeValue
#undef AdjustTokenPrivileges
#undef CloseHandle
#undef InitiateSystemShutdown
#undef InitiateSystemShutdownEx
#undef ExitWindowsEx
#undef SetSystemPowerState

static int NativeCli(void)
{
	const char *invalid[] = { NULL, "", "0", "0x", "x", "12", "0X12", "0x-1", "0x+1", "0x 1", "0x1z", "0x1 ", "0x10000000000000000" };
	const char *shortArguments[] = { "", "-", "-u", "-up", "-upd", "-upda", "-updat", "-update" };
	uint64_t value;
	size_t i;
	for (i = 0; i < sizeof(invalid) / sizeof(invalid[0]); ++i)
	{
		CHECK(!Service_ParseAddress(invalid[i], &value));
		CHECK(!Console_ParseAddress(invalid[i], &value));
	}
	CHECK(Service_ParseAddress("0x0", &value) && value == 0);
	CHECK(Console_ParseAddress("0xAbCd", &value) && value == 0xabcd);
	CHECK(Service_ParseAddress("0xAbCd", &value) && value == 0xabcd);
	if (sizeof(uintptr_t) == 8)
	{
		CHECK(Service_ParseAddress("0xffffffffffffffff", &value) && value == UINT64_MAX);
		CHECK(Console_ParseAddress("0xffffffffffffffff", &value) && value == UINT64_MAX);
	}
	else
	{
		CHECK(!Service_ParseAddress("0x100000000", &value));
		CHECK(!Console_ParseAddress("0x100000000", &value));
	}
	for (i = 0; i < sizeof(shortArguments) / sizeof(shortArguments[0]); ++i) { CHECK(!Service_IsUpdate(shortArguments[i])); }
	CHECK(Service_IsUpdate("-update:"));
	CHECK(Service_IsUpdate("-update:*S"));
	CHECK(!Service_IsUpdate("-updatE:"));
	return 0;
}
static int NativeDialogStrings(void)
{
	char mesh[100], server[100], originalMesh[100], originalServer[100], display[256];
	int site;
	memset(mesh, 'a', sizeof(mesh)); mesh[0] = '0'; mesh[1] = 'x'; mesh[99] = 0;
	memset(server, 'b', sizeof(server)); server[99] = 0;
	memcpy(originalMesh, mesh, sizeof(mesh)); memcpy(originalServer, server, sizeof(server));
	for (site = 0; site < 2; ++site)
	{
		CHECK(strlen(Dialog_DisplayIdentifier(mesh, 2, display)) == 42 && display[0] == 'a');
		CHECK(strlen(Dialog_DisplayIdentifier(server, 0, display)) == 42 && display[0] == 'b');
		CHECK(memcmp(mesh, originalMesh, sizeof(mesh)) == 0);
		CHECK(memcmp(server, originalServer, sizeof(server)) == 0);
		CHECK(strcmp(Dialog_DisplayIdentifier(NULL, 2, display), "(None)") == 0);
		CHECK(strcmp(Dialog_DisplayIdentifier("short", 0, display), "short") == 0);
		CHECK(strcmp(Dialog_DisplayIdentifier("", 2, display), "") == 0);
	}
	CHECK(wcscmp(Dialog_ButtonLabel(NULL, L"Install / Update"), L"Install / Update") == 0);
	CHECK(wcscmp(Dialog_ButtonLabel(L"", L"Install"), L"Install") == 0);
	CHECK(wcscmp(Dialog_ButtonLabel(L"Translated", L"Install"), L"Translated") == 0);
	return 0;
}
static int NativePaths(void)
{
	char huge[sizeof(ILibScratchPad2) + 1];
	CHECK(strcmp(MeshAgent_MakeAbsolutePathEx("C:\\test\\agent", ".db", 0), "C:\\test\\agent.db") == 0);
	CHECK(strcmp(MeshAgent_MakeAbsolutePathEx("C:\\test.dir\\agent", ".db", 0), "C:\\test.dir\\agent.db") == 0);
	CHECK(strcmp(MeshAgent_MakeAbsolutePathEx("C:\\test.dir\\agent.exe", ".db", 0), "C:\\test.dir\\agent.db") == 0);
	CHECK(strcmp(MeshAgent_MakeAbsolutePathEx("C:/test.dir/agent", ".db", 0), "C:/test.dir/agent.db") == 0);
	CHECK(strcmp(MeshAgent_MakeAbsolutePathEx("C:\\test\\agent.", ".db", 0), "C:\\test\\agent.db") == 0);
	memset(huge, 'a', sizeof(huge)); huge[sizeof(huge) - 1] = 0;
	CHECK(MeshAgent_MakeAbsolutePathEx(huge, ".db", 0)[0] == 0);
	huge[sizeof(ILibScratchPad2) - 2] = 0;
	CHECK(MeshAgent_MakeAbsolutePathEx(huge, ".db", 0)[0] == 0);
	huge[0] = '.';
	CHECK(MeshAgent_MakeAbsolutePathEx("agent", huge, 0)[0] == 0);
	return 0;
}
static void ResetPower(void)
{
	tokenFailure = lookupFailure = adjustFailure = actionFailure = 0;
	tokenOpens = tokenCloses = adjustments = shutdownCalls = restored = 0;
}
static int NativePower(void)
{
	int force, action, failure;
	for (action = POWERSTATE_SHUTDOWN; action <= POWERSTATE_REBOOT; ++action)
	{
		for (force = 0; force <= 1; ++force)
		{
			ResetPower();
			CHECK(MeshInfo_PowerState(action, force) == 1);
			CHECK(shutdownCalls == 1 && capturedForce == force && capturedReboot == (action == POWERSTATE_REBOOT));
			CHECK(tokenOpens == 1 && tokenCloses == 1 && adjustments == 2 && restored);
			ResetPower();
			CHECK(MeshInfo_PowerState_MinCore(action, force) == 1);
			CHECK(shutdownCalls == 1 && capturedForce == force && capturedReboot == (action == POWERSTATE_REBOOT));
		}
	}
	for (failure = 1; failure <= 5; ++failure)
	{
		ResetPower();
		tokenFailure = failure == 1; lookupFailure = failure == 2;
		adjustFailure = failure == 3 ? 1 : (failure == 4 ? 2 : 0); actionFailure = failure == 5;
		CHECK(MeshInfo_PowerState(POWERSTATE_SHUTDOWN, 0) == 0);
		CHECK(tokenOpens == tokenCloses);
		CHECK(shutdownCalls == (failure == 5));
		if (failure >= 4) { CHECK(restored); }
	}
	ResetPower(); actionFailure = 1;
	CHECK(MeshInfo_PowerState_MinCore(POWERSTATE_REBOOT, 1) == 0);
	return 0;
}

static int liveImages, liveGraphics;
static _GdipCreateBitmapFromStream realDecode;
static _GdipCreateBitmapFromScan0 realScan;
static _GdipGetImageGraphicsContext realGraphics;
static _GdipDisposeImage realDispose;
static _GdipDeleteGraphics realDeleteGraphics;
static int __stdcall ObserveDecode(void *stream, void **image)
{
	int result = realDecode(stream, image);
	if (*image != NULL) { ++liveImages; }
	return result;
}
static int __stdcall ObserveScan(int w, int h, int stride, int format, BYTE *scan, void **image)
{
	int result = realScan(w, h, stride, format, scan, image);
	if (*image != NULL) { ++liveImages; }
	return result;
}
static int __stdcall ObserveGraphics(void *image, void **graphics)
{
	int result = realGraphics(image, graphics);
	if (*graphics != NULL) { ++liveGraphics; }
	return result;
}
static int __stdcall ObserveDispose(void *image)
{
	int result = realDispose(image);
	if (result == 0) { --liveImages; }
	return result;
}
static int __stdcall ObserveDeleteGraphics(void *graphics)
{
	int result = realDeleteGraphics(graphics);
	if (result == 0) { --liveGraphics; }
	return result;
}
static void ObserveGdiResources(void)
{
	realDecode = __GdipCreateBitmapFromStream; __GdipCreateBitmapFromStream = ObserveDecode;
	realScan = __GdipCreateBitmapFromScan0; __GdipCreateBitmapFromScan0 = ObserveScan;
	realGraphics = __GdipGetImageGraphicsContext; __GdipGetImageGraphicsContext = ObserveGraphics;
	realDispose = __GdipDisposeImage; __GdipDisposeImage = ObserveDispose;
	realDeleteGraphics = __GdipDeleteGraphics; __GdipDeleteGraphics = ObserveDeleteGraphics;
}

static IStream *observedStream;
static _SHCreateMemStream realStream;
static IStream *__stdcall ObserveStream(void *bytes, uint32_t length)
{
	observedStream = realStream(bytes, length);
	if (observedStream != NULL) { observedStream->lpVtbl->AddRef(observedStream); }
	return observedStream;
}
static IStream *__stdcall FailStream(void *bytes, uint32_t length) { (void)bytes; (void)length; return NULL; }
static int __stdcall FailImage(void *stream, void **image) { (void)stream; (void)image; return 1; }
static int __stdcall FailFormat(void *image, int *format) { (void)image; (void)format; return 1; }
static int __stdcall FailScan(int w, int h, int stride, int format, BYTE *scan, void **image) { (void)w; (void)h; (void)stride; (void)format; (void)scan; (void)image; return 1; }
static int __stdcall FailResolution(void *image, float *dpi) { (void)image; (void)dpi; return 1; }
static int __stdcall FailSetResolution(void *image, float x, float y) { (void)image; (void)x; (void)y; return 1; }
static int __stdcall FailMode(void *graphics, int mode) { (void)graphics; (void)mode; return 1; }
static int __stdcall FailDraw(void *graphics, void *image, int x, int y, int w, int h) { (void)graphics; (void)image; (void)x; (void)y; (void)w; (void)h; return 1; }
static int __stdcall FailBitmap(void *image, HBITMAP *bitmap, int color) { (void)image; (void)bitmap; (void)color; return 1; }
static int NativeDialogImage(void)
{
	const char *symbols[] = { "GdipCreateBitmapFromStream", "GdiplusStartup", "SHCreateMemStream", "GdipCreateHBITMAPFromBitmap", "GdipGetImagePixelFormat", "GdipCreateBitmapFromScan0", "GdipGetImageHorizontalResolution", "GdipGetImageVerticalResolution", "GdipBitmapSetResolution", "GdipGetImageGraphicsContext", "GdipSetSmoothingMode", "GdipSetInterpolationMode", "GdipDrawImageRectI", "GdipDisposeImage", "GdiplusShutdown", "GdipDeleteGraphics" };
	DWORD baseline;
	size_t i;
	HBITMAP bitmap;
	BITMAP info;
	for (failLibrary = 1; failLibrary <= 2; ++failLibrary)
	{
		libraryCalls = 0; GdiPlusFlat_Init();
		CHECK(_gdip == NULL && _shm == NULL && GdiPlusToken == NULL && libraryReferences == 0);
	}
	failLibrary = 0;
	for (i = 0; i < sizeof(symbols) / sizeof(symbols[0]); ++i)
	{
		missingSymbol = symbols[i]; GdiPlusFlat_Init();
		CHECK(_gdip == NULL && _shm == NULL && GdiPlusToken == NULL && libraryReferences == 0);
		CHECK(__GdipCreateBitmapFromStream == NULL && __GdipDeleteGraphics == NULL && __SHCreateMemStream2 == NULL);
		CHECK(GetScaledImage(image_b64, strlen(image_b64), 32, 32) == NULL);
	}
	missingSymbol = NULL; failStartup = 1; GdiPlusFlat_Init();
	CHECK(_gdip == NULL && _shm == NULL && GdiPlusToken == NULL && libraryReferences == 0);
	failStartup = 0; GdiPlusFlat_Init(); CHECK(GdiPlusToken != NULL);
	failAllocation = 1;
	CHECK(GetScaledImage(image_b64, strlen(image_b64), 32, 32) == NULL && allocations == 0);
	failAllocation = 0;
	CHECK(GetScaledImage("!!!", 3, 32, 32) == NULL && allocations == 0);
	CHECK(GetScaledImage("bm90IGFuIGltYWdl", 16, 32, 32) == NULL && allocations == 0);
	CHECK(GetScaledImage(NULL, 0, 32, 32) == NULL);
	CHECK(GetScaledImage(image_b64, strlen(image_b64), 0, 32) == NULL);
	/* Warm GDI+ before counting process GDI objects. */
	bitmap = GetScaledImage(image_b64, strlen(image_b64), 32, 32); CHECK(bitmap != NULL); DeleteObject(bitmap);
	baseline = GetGuiResources(GetCurrentProcess(), GR_GDIOBJECTS);
	realStream = __SHCreateMemStream2; __SHCreateMemStream2 = ObserveStream;
	ObserveGdiResources();
	for (i = 0; i < 100; ++i)
	{
		bitmap = GetScaledImage(image_b64, strlen(image_b64), 32, 24);
		CHECK(bitmap != NULL && GetObject(bitmap, sizeof(info), &info) == sizeof(info));
		CHECK(info.bmWidth == 32 && info.bmHeight == 24);
		CHECK(observedStream != NULL && observedStream->lpVtbl->Release(observedStream) == 0);
		observedStream = NULL;
		CHECK(DeleteObject(bitmap) && allocations == 0 && liveImages == 0 && liveGraphics == 0);
	}
	CHECK(GetGuiResources(GetCurrentProcess(), GR_GDIOBJECTS) == baseline);
	/* Compare each failure across a complete GDI+ lifetime, not a previous warm instance. */
#define IMAGE_FAILURE(pointer, failure) do { \
	GdiPlusFlat_Release(); baseline = GetGuiResources(GetCurrentProcess(), GR_GDIOBJECTS); \
	GdiPlusFlat_Init(); ObserveGdiResources(); realStream = __SHCreateMemStream2; __SHCreateMemStream2 = ObserveStream; pointer = failure; \
	CHECK(GetScaledImage(image_b64, strlen(image_b64), 32, 32) == NULL); \
	CHECK(allocations == 0 && liveImages == 0 && liveGraphics == 0); \
	if (observedStream != NULL) { CHECK(observedStream->lpVtbl->Release(observedStream) == 0); observedStream = NULL; } \
	GdiPlusFlat_Release(); CHECK(GetGuiResources(GetCurrentProcess(), GR_GDIOBJECTS) == baseline); \
	} while (0)
	IMAGE_FAILURE(__SHCreateMemStream2, FailStream);
	IMAGE_FAILURE(__GdipCreateBitmapFromStream, FailImage);
	IMAGE_FAILURE(__GdipGetImagePixelFormat, FailFormat);
	IMAGE_FAILURE(__GdipCreateBitmapFromScan0, FailScan);
	IMAGE_FAILURE(__GdipGetImageHorizontalResolution, FailResolution);
	IMAGE_FAILURE(__GdipGetImageVerticalResolution, FailResolution);
	IMAGE_FAILURE(__GdipBitmapSetResolution, FailSetResolution);
	IMAGE_FAILURE(__GdipGetImageGraphicsContext, FailImage);
	IMAGE_FAILURE(__GdipSetSmoothingMode, FailMode);
	IMAGE_FAILURE(__GdipSetInterpolationMode, FailMode);
	IMAGE_FAILURE(__GdipDrawImageRectI, FailDraw);
	IMAGE_FAILURE(__GdipCreateHBITMAPFromBitmap, FailBitmap);
#undef IMAGE_FAILURE
	GdiPlusFlat_Release();
	return 0;
}
int UtilityMain(const char *caseName)
{
	int result;
	if (strcmp(caseName, "Cli") == 0) { result = NativeCli(); }
	else if (strcmp(caseName, "DialogStrings") == 0) { result = NativeDialogStrings(); }
	else if (strcmp(caseName, "DialogImage") == 0) { result = NativeDialogImage(); }
	else if (strcmp(caseName, "Paths") == 0) { result = NativePaths(); }
	else if (strcmp(caseName, "Power") == 0) { result = NativePower(); }
	else { fprintf(stderr, "Unknown utility case: %s\n", caseName); return 2; }
	if (result == 0) { printf("%s PASS\n", caseName); }
	return result;
}

/* SCM and initialization substitutes drive the production lifecycle functions. */
#include <wtsapi32.h>
typedef int MeshCommand_AuthInfo_CapabilitiesMask;
typedef int ILib_DumpEnabledContext;
typedef struct MeshAgentHostContainer
{
	void *chain;
	int exitCode;
	int serviceReserved;
	void (*serviceReady)(struct MeshAgentHostContainer*);
} MeshAgentHostContainer;
static MeshAgentHostContainer *agent;
static MeshAgentHostContainer *serviceStopTimer;
static SERVICE_STATUS serviceStatus;
static SERVICE_STATUS_HANDLE serviceStatusHandle;
static SRWLOCK serviceLock = SRWLOCK_INIT;
static int serviceStopRequested, serviceInitialized;
static char *serviceName = "ma-028-MeshTest";
static DWORD g_serviceArgc;
static char **g_serviceArgv;
static int scenario, created, destroyed, stopped, marker, running, stateFailure, statusCount;
static SERVICE_STATUS statuses[64];
static void (*pendingTimer)(void*);
static void *pendingObject;
static DWORD WINAPI ServiceControlHandler(DWORD, DWORD, void*, void*);
static void MeshAgent_ServiceInitialized(MeshAgentHostContainer*);
static BOOL WINAPI NativeSetStatus(SERVICE_STATUS_HANDLE handle, LPSERVICE_STATUS status)
{
	(void)handle;
	if (statusCount >= 64) { stateFailure = 1; return FALSE; }
	statuses[statusCount++] = *status;
	if (status->dwCurrentState == SERVICE_RUNNING)
	{
		++running;
		if (marker != 1 || scenario <= 2) { stateFailure = 1; }
	}
	if (status->dwCurrentState == SERVICE_START_PENDING || status->dwCurrentState == SERVICE_STOP_PENDING)
	{
		if (status->dwCheckPoint == 0 || status->dwWaitHint == 0 || status->dwControlsAccepted != 0) { stateFailure = 1; }
	}
	printf("STATE %lu MARKER %d ERROR %lu\n", status->dwCurrentState, marker, status->dwWin32ExitCode);
	return TRUE;
}
static SERVICE_STATUS_HANDLE WINAPI NativeRegister(LPCSTR name, LPHANDLER_FUNCTION_EX handler, LPVOID context)
{
	(void)name; (void)context;
	if (scenario == 0) { handler(SERVICE_CONTROL_STOP, 0, NULL, NULL); }
	return (SERVICE_STATUS_HANDLE)(uintptr_t)1;
}
static void NativeMarker(const char *text)
{
	assert(strcmp(text, "SERVICE_INIT_COMPLETE") == 0);
	++marker;
	puts(text);
}
static MeshAgentHostContainer *MeshAgent_Create(MeshCommand_AuthInfo_CapabilitiesMask capabilities)
{
	MeshAgentHostContainer *current;
	(void)capabilities;
	if (scenario == 5) { return NULL; }
	++created;
	current = (MeshAgentHostContainer*)calloc(1, sizeof(*current));
	assert(current != NULL);
	current->chain = current;
	return current;
}
static void MeshAgent_Destroy(MeshAgentHostContainer *current)
{
	assert(agent == NULL);
	++destroyed;
	free(current);
}
static void MeshAgent_Stop(MeshAgentHostContainer *current)
{
	assert(current == agent && destroyed == 0);
	++stopped;
}
static void NativeTimer(void *chain, void *object, int delay, void (*callback)(void*), void (*cleanup)(void*))
{
	(void)chain; (void)delay; (void)cleanup;
	pendingTimer = callback;
	pendingObject = object;
}
static int MeshAgent_Start(MeshAgentHostContainer *current, int argc, char **argv)
{
	void (*timer)(void*);
	(void)argc; (void)argv;
	/* Removing the connection timer must not remove the lifecycle poll. */
	if (pendingObject == current) { pendingTimer = NULL; }
	if (scenario == 1 || scenario == 2)
	{
		ServiceControlHandler(SERVICE_CONTROL_STOP, 0, NULL, NULL);
		if (scenario == 2) { ServiceControlHandler(SERVICE_CONTROL_STOP, 0, NULL, NULL); }
	}
	if (scenario == 6) { current->exitCode = ERROR_INVALID_DATA; return 0; }
	MeshAgent_ServiceInitialized(current);
	MeshAgent_ServiceInitialized(current);
	if (scenario >= 3) { ServiceControlHandler(SERVICE_CONTROL_STOP, 0, NULL, NULL); }
	if (scenario == 4) { ServiceControlHandler(SERVICE_CONTROL_STOP, 0, NULL, NULL); }
	timer = pendingTimer;
	pendingTimer = NULL;
	assert(timer != NULL);
	timer(pendingObject);
	assert(stopped != 0 && pendingTimer == NULL);
	return 0;
}
#define ILibGetBaseTimer(chain) (chain)
#define ILibLifeTime_AddEx NativeTimer
#define SetServiceStatus NativeSetStatus
#define RegisterServiceCtrlHandlerExA NativeRegister
#define ILib_WindowsExceptionFilterEx(code, info, context) EXCEPTION_EXECUTE_HANDLER
#define ILib_WindowsExceptionDebugEx(context) ((void)0)
#define ILIBLOGMESSSAGE NativeMarker
#include "service-native-lifecycle.inc"
#undef SetServiceStatus
#undef RegisterServiceCtrlHandlerExA

static DWORD WINAPI NativeServiceThread(void *context)
{
	(void)context;
	ServiceMain(0, NULL);
	return 0;
}
static int NativeState(void)
{
	for (scenario = 0; scenario < 7; ++scenario)
	{
		HANDLE thread;
		DWORD expected = scenario == 5 ? ERROR_NOT_ENOUGH_MEMORY : (scenario == 6 ? ERROR_INVALID_DATA : NO_ERROR);
		created = destroyed = stopped = marker = running = stateFailure = statusCount = 0;
		serviceStopRequested = serviceInitialized = 0;
		serviceStatusHandle = 0;
		pendingTimer = NULL;
		thread = CreateThread(NULL, 0, NativeServiceThread, NULL, 0, NULL);
		CHECK(thread != NULL);
		CHECK(WaitForSingleObject(thread, 10000) == WAIT_OBJECT_0);
		CHECK(CloseHandle(thread));
		CHECK(!stateFailure && agent == NULL && destroyed == created);
		CHECK(statusCount > 0 && statuses[statusCount - 1].dwCurrentState == SERVICE_STOPPED);
		CHECK(statuses[statusCount - 1].dwWin32ExitCode == expected);
		CHECK(created == (scenario == 5 ? 0 : 1));
		CHECK(running == (scenario == 3 || scenario == 4 ? 1 : 0));
		CHECK(marker == (scenario < 5 ? 1 : 0));
	}
	serviceStatusHandle = 0;
	serviceStopRequested = 0;
	CHECK(CtrlHandler(CTRL_C_EVENT) && serviceStopRequested);
	CHECK(CtrlHandler(CTRL_BREAK_EVENT) && !CtrlHandler(CTRL_CLOSE_EVENT));
	puts("State PASS");
	return 0;
}
int main(int argc, char **argv)
{
	if (argc != 2) { return 2; }
	return strcmp(argv[1], "State") == 0 ? NativeState() : UtilityMain(argv[1]);
}
