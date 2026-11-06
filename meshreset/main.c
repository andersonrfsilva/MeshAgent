/*
Copyright 2018 Intel Corporation

Licensed under the Apache License, Version 2.0 (the "License");
you may not use this file except in compliance with the License.
You may obtain a copy of the License at

   http://www.apache.org/licenses/LICENSE-2.0

Unless required by applicable law or agreed to in writing, software
distributed under the License is distributed on an "AS IS" BASIS,
WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
See the License for the specific language governing permissions and
limitations under the License.
*/

#include <winsock2.h>
#include <windows.h>
#include <shellapi.h>
#include <stdio.h>
#include <wchar.h>
#include "..\microstack\ILibParsers.h"
#include <wctype.h>
#include "..\microstack\ILibSimpleDataStore.h"

#define PATH_CAPACITY 32768
#define STOP_TIMEOUT 30000

static int failure(const char *operation)
{
	fprintf(stderr, "%s failed (Windows error %lu).\n", operation, GetLastError());
	return 0;
}

static int status(SC_HANDLE service, SERVICE_STATUS_PROCESS *value)
{
	DWORD size;
	return QueryServiceStatusEx(service, SC_STATUS_PROCESS_INFO, (BYTE*)value, sizeof(*value), &size) ? 1 : failure("QueryServiceStatusEx");
}

static int canonical(const wchar_t *path, wchar_t *result)
{
	HANDLE file;
	DWORD length, attributes;
	if (!((iswalpha(path[0]) && path[1] == L':' && path[2] == L'\\') || (path[0] == L'\\' && path[1] == L'\\')))
	{
		SetLastError(ERROR_BAD_PATHNAME);
		return failure("Absolute executable path required");
	}
	attributes = GetFileAttributesW(path);
	if (attributes == INVALID_FILE_ATTRIBUTES || (attributes & FILE_ATTRIBUTE_DIRECTORY)) { return failure("Executable file required"); }
	file = CreateFileW(path, FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
	if (file == INVALID_HANDLE_VALUE) { return failure("Open executable path"); }
	length = GetFinalPathNameByHandleW(file, result, PATH_CAPACITY, FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
	CloseHandle(file);
	if (!length || length >= PATH_CAPACITY) { return failure("Canonical executable path"); }
	return 1;
}

static int configuredPath(SC_HANDLE service, wchar_t *path)
{
	DWORD bytes = 0;
	QUERY_SERVICE_CONFIGW *config;
	wchar_t **args;
	int count, ok = 0;
	QueryServiceConfigW(service, NULL, 0, &bytes);
	if (GetLastError() != ERROR_INSUFFICIENT_BUFFER) { return failure("QueryServiceConfigW size"); }
	config = (QUERY_SERVICE_CONFIGW*)malloc(bytes);
	if (config == NULL) { return 0; }
	if (!QueryServiceConfigW(service, config, bytes, &bytes)) { failure("QueryServiceConfigW"); goto done; }
	if (config->dwServiceType != SERVICE_WIN32_OWN_PROCESS)
	{
		fprintf(stderr, "Only a dedicated own-process service can be reset.\n");
		goto done;
	}
	args = CommandLineToArgvW(config->lpBinaryPathName, &count);
	if (args == NULL) { failure("Parse service executable"); goto done; }
	if (count > 0 && wcslen(args[0]) > 4 && _wcsicmp(args[0] + wcslen(args[0]) - 4, L".exe") == 0)
	{
		ok = canonical(args[0], path);
	}
	else { fprintf(stderr, "Missing or ambiguous service executable path.\n"); }
	LocalFree(args);
 done:
	free(config);
	return ok;
}

static int processMatches(HANDLE process, const wchar_t *path)
{
	wchar_t image[PATH_CAPACITY], resolved[PATH_CAPACITY];
	DWORD size = PATH_CAPACITY;
	if (!QueryFullProcessImageNameW(process, 0, image, &size)) { return failure("QueryFullProcessImageNameW"); }
	if (!canonical(image, resolved)) { return 0; }
	if (_wcsicmp(path, resolved) != 0)
	{
		fprintf(stderr, "Service process path does not match its configured executable.\n");
		return 0;
	}
	return 1;
}

static int stopService(SC_HANDLE service, const wchar_t *path)
{
	SERVICE_STATUS_PROCESS state;
	SERVICE_STATUS control;
	HANDLE process = NULL;
	DWORD pid, checkpoint, interval;
	ULONGLONG deadline, progress, now;
	int ok = 0, stalled = 0;
	if (!status(service, &state)) { return 0; }
	if (state.dwCurrentState == SERVICE_STOPPED) { return 1; }
	pid = state.dwProcessId;
	if (!pid) { fprintf(stderr, "Service has no stable process identity.\n"); return 0; }
	process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE | PROCESS_TERMINATE, FALSE, pid);
	if (process == NULL) { return failure("Open service process"); }
	if (!processMatches(process, path)) { goto done; }
	if (!status(service, &state) || state.dwProcessId != pid) { goto done; }
	if (state.dwCurrentState != SERVICE_STOP_PENDING && !ControlService(service, SERVICE_CONTROL_STOP, &control))
	{
		if (GetLastError() != ERROR_SERVICE_NOT_ACTIVE) { failure("ControlService STOP"); goto done; }
	}
	progress = GetTickCount64();
	deadline = progress + STOP_TIMEOUT;
	checkpoint = state.dwCheckPoint;
	while (GetTickCount64() < deadline)
	{
		if (!status(service, &state)) { goto done; }
		if (state.dwCurrentState == SERVICE_STOPPED) { ok = 1; goto done; }
		if (state.dwProcessId != pid) { fprintf(stderr, "Service process identity changed.\n"); goto done; }
		if (state.dwCheckPoint != checkpoint) { checkpoint = state.dwCheckPoint; progress = GetTickCount64(); stalled = 0; }
		if (!stalled && state.dwWaitHint && GetTickCount64() - progress > state.dwWaitHint)
		{
			fprintf(stderr, "Service stop checkpoint stalled; waiting until the stop deadline.\n");
			stalled = 1;
		}
		interval = state.dwWaitHint / 10;
		if (interval < 100) { interval = 100; }
		if (interval > 1000) { interval = 1000; }
		now = GetTickCount64();
		if (now >= deadline) { break; }
		if (interval > deadline - now) { interval = (DWORD)(deadline - now); }
		Sleep(interval);
	}
	if (!processMatches(process, path) || !status(service, &state)) { goto done; }
	if (state.dwCurrentState == SERVICE_STOPPED) { ok = 1; goto done; }
	if (state.dwProcessId != pid || state.dwCurrentState != SERVICE_STOP_PENDING || WaitForSingleObject(process, 0) != WAIT_TIMEOUT)
	{
		fprintf(stderr, "Refusing forced stop: process identity or service state changed.\n");
		goto done;
	}
	if (!TerminateProcess(process, ERROR_SERVICE_REQUEST_TIMEOUT)) { failure("Terminate verified service process"); goto done; }
	if (WaitForSingleObject(process, 5000) != WAIT_OBJECT_0) { fprintf(stderr, "Process termination was not confirmed.\n"); goto done; }
	deadline = GetTickCount64() + 5000;
	do
	{
		if (!status(service, &state)) { goto done; }
		if (state.dwCurrentState == SERVICE_STOPPED) { ok = 1; goto done; }
		Sleep(100);
	} while (GetTickCount64() < deadline);
 done:
	CloseHandle(process);
	if (!ok) { fprintf(stderr, "Service stop not confirmed; no datastore or files changed.\n"); }
	return ok;
}

static int resetDatabase(const wchar_t *path)
{
	char utf8[PATH_CAPACITY * 3];
	ILibSimpleDataStore db;
	int ok = 1;
	DWORD attributes = GetFileAttributesW(path);
	if (attributes == INVALID_FILE_ATTRIBUTES || (attributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)))
	{
		return failure("Verified adjacent database required");
	}
	if (!WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, path, -1, utf8, sizeof(utf8), NULL, NULL)) { return failure("Database UTF-8 path"); }
	db = ILibSimpleDataStore_Create(utf8);
	if (db == NULL) { fprintf(stderr, "Cannot open database.\n"); return 0; }
	if (ILibSimpleDataStore_IsCacheOnly(db)) { ok = 0; }
	else if (ILibSimpleDataStore_GetHash(db, "CoreModule") != NULL)
	{
		ok = ILibSimpleDataStore_Delete(db, "CoreModule") == 1;
		ILibSimpleDataStore_ConfigCompact(db, 0);
		if (ok) { ok = ILibSimpleDataStore_Compact(db) == 0; }
		if (ok) { ok = ILibSimpleDataStore_GetHash(db, "CoreModule") == NULL; }
	}
	ILibSimpleDataStore_Close(db);
	if (!ok) { fprintf(stderr, "Database reset failed; service remains stopped.\n"); }
	return ok;
}

static int restartService(SC_HANDLE service)
{
	SERVICE_STATUS_PROCESS state;
	ULONGLONG deadline = GetTickCount64() + STOP_TIMEOUT;
	if (!StartServiceW(service, 0, NULL)) { return failure("StartServiceW"); }
	do
	{
		if (!status(service, &state)) { return 0; }
		if (state.dwCurrentState == SERVICE_RUNNING) { return 1; }
		if (state.dwCurrentState != SERVICE_START_PENDING) { break; }
		Sleep(100);
	} while (GetTickCount64() < deadline);
	fprintf(stderr, "Service restart was not confirmed.\n");
	return 0;
}

static int deleteFile(const wchar_t *path)
{
	DWORD attributes = GetFileAttributesW(path);
	if (attributes == INVALID_FILE_ATTRIBUTES && GetLastError() == ERROR_FILE_NOT_FOUND) { return 1; }
	if (attributes == INVALID_FILE_ATTRIBUTES || (attributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)))
	{
		return failure("Refusing unverified installation artifact");
	}
	return DeleteFileW(path) ? 1 : failure("Delete selected installation artifact");
}

static void uninstallMetadata(const wchar_t *directory)
{
	const wchar_t *key = L"Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\MeshCentralAgent";
	REGSAM views[] = { KEY_WOW64_32KEY, KEY_WOW64_64KEY };
	int i;
	for (i = 0; i < 2; ++i)
	{
		HKEY handle;
		wchar_t location[PATH_CAPACITY], full[PATH_CAPACITY];
		DWORD type, bytes = sizeof(location), length;
		LONG result = RegOpenKeyExW(HKEY_LOCAL_MACHINE, key, 0, KEY_QUERY_VALUE | views[i], &handle);
		if (result == ERROR_FILE_NOT_FOUND) { continue; }
		if (result != ERROR_SUCCESS) { fprintf(stderr, "Uninstall metadata retained: cannot inspect installation path.\n"); continue; }
		result = RegQueryValueExW(handle, L"InstallLocation", NULL, &type, (BYTE*)location, &bytes);
		CloseHandle(handle);
		if (result != ERROR_SUCCESS || type != REG_SZ || bytes < sizeof(wchar_t) || bytes > sizeof(location) || location[bytes / sizeof(wchar_t) - 1] != 0)
		{
			fprintf(stderr, "Uninstall metadata retained: no verified installation path.\n");
			continue;
		}
		if (wcslen(location) < 3 || !iswalpha(location[0]) || location[1] != L':' || location[2] != L'\\')
		{
			fprintf(stderr, "Uninstall metadata retained: absolute installation path required.\n");
			continue;
		}
		length = GetFullPathNameW(location, PATH_CAPACITY, full, NULL);
		if (length && length < PATH_CAPACITY && full[length - 1] == L'\\') { full[--length] = 0; }
		if (length && length < PATH_CAPACITY && _wcsicmp(full, directory + 4) == 0)
		{
			if (RegDeleteKeyExW(HKEY_LOCAL_MACHINE, key, views[i], 0) != ERROR_SUCCESS) { fprintf(stderr, "Matching uninstall metadata could not be removed.\n"); }
		}
		else { fprintf(stderr, "Uninstall metadata retained: installation path does not match selected service.\n"); }
	}
}

static void usage(void)
{
	puts("MeshCentral Agent Reset & Removal Tool\n\nUsage:\n  MeshReset64.exe RESET <service-name>\n  MeshReset64.exe REMOVE <service-name>\n\nRun mutations with administrator privileges. Only the named service is targeted.\nRESET removes CoreModule from its adjacent .db, then restarts the selected service.\nREMOVE deletes the selected service, executable and adjacent .db; unrelated files remain.");
}

int wmain(int argc, wchar_t **argv)
{
	SC_HANDLE manager = NULL, service = NULL;
	wchar_t executable[PATH_CAPACITY], database[PATH_CAPACITY], directory[PATH_CAPACITY];
	wchar_t *extension, *slash;
	int remove, ok = 0;
	ULONGLONG deadline;
	if (!SetDefaultDllDirectories(LOAD_LIBRARY_SEARCH_SYSTEM32)) { failure("SetDefaultDllDirectories"); return 1; }
	if (argc == 1 || (argc == 2 && wcscmp(argv[1], L"-?") == 0)) { usage(); return 0; }
	if (argc != 3 || !argv[2][0] || (_wcsicmp(argv[1], L"RESET") != 0 && _wcsicmp(argv[1], L"REMOVE") != 0)) { usage(); return 1; }
	remove = _wcsicmp(argv[1], L"REMOVE") == 0;
	manager = OpenSCManagerW(NULL, NULL, SC_MANAGER_CONNECT);
	if (manager == NULL) { failure("OpenSCManagerW"); goto done; }
	service = OpenServiceW(manager, argv[2], SERVICE_QUERY_CONFIG | SERVICE_QUERY_STATUS | SERVICE_STOP | (remove ? DELETE : SERVICE_START));
	if (service == NULL) { failure("Open selected service"); goto done; }
	if (!configuredPath(service, executable)) { goto done; }
	wcscpy_s(database, PATH_CAPACITY, executable);
	extension = wcsrchr(database, L'.');
	slash = wcsrchr(database, L'\\');
	if (extension == NULL || slash == NULL || extension < slash || _wcsicmp(extension, L".exe") != 0) { fprintf(stderr, "Invalid executable extension.\n"); goto done; }
	wcscpy_s(extension, PATH_CAPACITY - (extension - database), L".db");
	wcscpy_s(directory, PATH_CAPACITY, executable);
	*wcsrchr(directory, L'\\') = 0;
	if (wcslen(directory) <= 7) { fprintf(stderr, "Refusing an installation at a directory root.\n"); goto done; }
	if (!stopService(service, executable)) { goto done; }
	if (!remove)
	{
		ok = resetDatabase(database) && restartService(service);
		goto done;
	}
	if (!DeleteService(service) && GetLastError() != ERROR_SERVICE_MARKED_FOR_DELETE) { failure("Delete selected service"); goto done; }
	CloseServiceHandle(service);
	service = NULL;
	deadline = GetTickCount64() + STOP_TIMEOUT;
	do
	{
		SC_HANDLE pending = OpenServiceW(manager, argv[2], SERVICE_QUERY_STATUS);
		if (pending == NULL)
		{
			if (GetLastError() == ERROR_SERVICE_DOES_NOT_EXIST) { ok = 1; break; }
			if (GetLastError() != ERROR_SERVICE_MARKED_FOR_DELETE) { failure("Check service deletion"); goto done; }
		}
		else { CloseServiceHandle(pending); }
		Sleep(100);
	} while (GetTickCount64() < deadline);
	if (!ok) { fprintf(stderr, "Service deletion pending; installation files retained.\n"); goto done; }
	ok = deleteFile(database) && deleteFile(executable);
	if (ok)
	{
		uninstallMetadata(directory);
		if (!RemoveDirectoryW(directory)) { fprintf(stderr, "Installation directory retained; unrelated files are not removed.\n"); }
	}
 done:
	if (service != NULL) { CloseServiceHandle(service); }
	if (manager != NULL) { CloseServiceHandle(manager); }
	return ok ? 0 : 1;
}
