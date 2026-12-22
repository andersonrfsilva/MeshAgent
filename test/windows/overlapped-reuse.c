// An OVERLAPPED that completed a 5-byte read is reused on a pipe that is already broken.
// The handler must see that error once with 0 bytes: not the old count, and not silence.
#include <winsock2.h>
#include <windows.h>
#include <stdio.h>
#include "microstack/ILibParsers.h"

static void *chain, *saved;
static int calls;
static ILibWaitHandle_ErrorStatus readStatus;
static DWORD readBytes;

static BOOL onRead(void *c, HANDLE h, ILibWaitHandle_ErrorStatus status, char *buffer, DWORD bytes, void *user)
{
	++calls; readStatus = status; readBytes = bytes;
	ILibStopChain(c);
	return(FALSE);
}
static void restore(void *user) { ILibChain_WaitHandle_RestoreState(chain, saved); }
static DWORD WINAPI deadline(LPVOID user)
{
	Sleep(10000);
	printf("FAIL: the read error was never delivered\n"); fflush(stdout);
	TerminateProcess(GetCurrentProcess(), 3);
	return(0);
}
int main(void)
{
	const char *name = "\\\\.\\pipe\\meshagent-overlapped-reuse";
	OVERLAPPED p = { 0 };
	DWORD n = 0;
	char buffer[16];
	HANDLE r, w;

	p.hEvent = CreateEvent(NULL, TRUE, FALSE, NULL);
	chain = ILibCreateChain();
	r = CreateNamedPipeA(name, PIPE_ACCESS_INBOUND | FILE_FLAG_OVERLAPPED | FILE_FLAG_FIRST_PIPE_INSTANCE, 0, 1, 64, 64, 0, NULL);
	w = CreateFileA(name, GENERIC_WRITE, 0, NULL, OPEN_EXISTING, 0, NULL);
	if (r == INVALID_HANDLE_VALUE || w == INVALID_HANDLE_VALUE) { printf("FAIL: pipe setup %lu\n", GetLastError()); return(1); }
	WriteFile(w, "hello", 5, &n, NULL);
	if (!ReadFile(r, buffer, sizeof(buffer), NULL, &p) && GetLastError() != ERROR_IO_PENDING) { return(1); }
	if (!GetOverlappedResult(r, &p, &n, TRUE) || n != 5) { printf("FAIL: first read %lu\n", n); return(1); }
	CloseHandle(w);

	saved = ILibChain_ReadAndSaveStateEx(chain, r, &p, buffer, sizeof(buffer), onRead, NULL, "overlapped-reuse");
	if (GetOverlappedResult(r, &p, &n, FALSE) || GetLastError() != ERROR_BROKEN_PIPE) { printf("FAIL: broken read reported as %lu, %lu bytes\n", GetLastError(), n); return(1); }
	CloseHandle(CreateThread(NULL, 0, deadline, NULL, 0, NULL));
	ILibLifeTime_Add(ILibGetBaseTimer(chain), &saved, 0, &restore, NULL);
	ILibStartChain(chain);
	if (calls != 1 || readStatus != ILibWaitHandle_ErrorStatus_IO_ERROR || readBytes != 0) { printf("FAIL: calls=%d status=%d bytes=%lu\n", calls, (int)readStatus, readBytes); return(1); }
	printf("OVERLAPPED_REUSE PASS\n");
	return(0);
}
