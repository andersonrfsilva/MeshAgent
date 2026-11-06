#include <windows.h>
#include <stdlib.h>
#include <string.h>

static SERVICE_STATUS_HANDLE handle;
static SERVICE_STATUS state;
static HANDLE stopEvent;
static DWORD delay;

static void report(DWORD current, DWORD checkpoint)
{
	state.dwServiceType = SERVICE_WIN32_OWN_PROCESS;
	state.dwCurrentState = current;
	state.dwControlsAccepted = current == SERVICE_RUNNING ? SERVICE_ACCEPT_STOP : 0;
	state.dwWin32ExitCode = NO_ERROR;
	state.dwCheckPoint = checkpoint;
	state.dwWaitHint = current == SERVICE_STOP_PENDING ? 5000 : 0;
	SetServiceStatus(handle, &state);
}

static void WINAPI control(DWORD command)
{
	if (command == SERVICE_CONTROL_STOP)
	{
		report(SERVICE_STOP_PENDING, 1);
		SetEvent(stopEvent);
	}
}

static void WINAPI serviceMain(DWORD argc, char **argv)
{
	DWORD elapsed;
	(void)argc;
	handle = RegisterServiceCtrlHandlerA(argv[0], control);
	if (!handle) { return; }
	stopEvent = CreateEventW(NULL, TRUE, FALSE, NULL);
	if (!stopEvent)
	{
		state.dwWin32ExitCode = GetLastError();
		state.dwCurrentState = SERVICE_STOPPED;
		SetServiceStatus(handle, &state);
		return;
	}
	report(SERVICE_RUNNING, 0);
	WaitForSingleObject(stopEvent, INFINITE);
	for (elapsed = 0; elapsed < delay; elapsed += 1000)
	{
		Sleep(1000);
		report(SERVICE_STOP_PENDING, elapsed / 1000 + 2);
	}
	CloseHandle(stopEvent);
	report(SERVICE_STOPPED, 0);
}

int main(int argc, char **argv)
{
	SERVICE_TABLE_ENTRYA table[] = { { "", serviceMain }, { NULL, NULL } };
	if (argc == 2 && strcmp(argv[1], "--decoy") == 0)
	{
		Sleep(INFINITE);
		return 0;
	}
	if (argc == 3 && strcmp(argv[1], "--delay") == 0) { delay = (DWORD)atoi(argv[2]); }
	return StartServiceCtrlDispatcherA(table) ? 0 : 1;
}
