/*
Copyright 2006 - 2022 Intel Corporation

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

#include <assert.h>
#ifdef MEMORY_CHECK
#define MEMCHECK(x) x
#else
#define MEMCHECK(x)
#endif

#if defined(WIN32) && !defined(_WIN32_WCE)
#define _CRTDBG_MAP_ALLOC
#include <crtdbg.h>
#endif


#include "ILibParsers.h"
#include "ILibRemoteLogging.h"
#include "ILibProcessPipe.h"
#ifdef WIN32
#include <bcrypt.h>
#ifdef _MSC_VER
#pragma comment(lib, "bcrypt.lib")
#endif
#endif
#ifndef WIN32
#include <fcntl.h>              /* Obtain O_* constant definitions */
#include <unistd.h>
#include <sys/types.h>
#include <sys/wait.h>
#if !defined( __APPLE__) && !defined(_FREEBSD)
	#include <pty.h>
#else
	#if defined(__APPLE__)
		#include <util.h>
	#else
		// open/freebsd
		#include <termios.h>
		// added for ILibProcessPipe_ForkPTY_BSD()
		#include <sys/ioctl.h>
		#include <stdlib.h>
		#include <errno.h>
	#endif
#endif
#endif


#if defined(__APPLE__)
#include <bsm/audit.h>
#include <bsm/audit_session.h>
#include <libproc.h>
#include <mach/mach.h>
#include <string.h>

// macOS Tahoe (26.x) audit-session-isolation fix for the -kvm0
// helper. The screen-capture / input-injection helper inherits the
// daemon's system-side audit session, where per-user XPC services
// like com.apple.replayd (which backs ReplayKit / ScreenCaptureKit)
// are unreachable. The cross-session XPC bootstrap-lookup fails with
// "xpc_error=[3: No such process]" and the helper returns empty
// (all-black) frames. Joining the console user's GUI audit session
// before exec fixes this.
//
// Two call sites are needed:
//   1. Pre-exec (in SpawnProcessEx4's fork-child, still root): does the
//      actual discovery — Tahoe forbids non-root processes from
//      enumerating with auditon() or calling audit_session_port() for
//      arbitrary asids. Root can do both.
//   2. Post-exec (in main.c -kvm0 branch, as the target uid): the
//      kernel resets the asid on exec, so we need to re-join from the
//      helper's main entry. The pre-exec join leaves enough kernel
//      state that the post-exec auditon visibility works.
static int ILibProcessPipe_TryJoinAsid_OSX(au_asid_t asid)
{
	mach_port_t port = MACH_PORT_NULL;
	if (audit_session_port(asid, &port) != 0) return -1;
	au_asid_t join_rc = audit_session_join(port);
	mach_port_deallocate(mach_task_self(), port);
	if (join_rc == AU_DEFAUDITSID || (int32_t)join_rc == -1) return -1;
	return 0;
}

int ILibProcessPipe_JoinUserAuditSession_OSX(uid_t uid);
int ILibProcessPipe_JoinUserAuditSession_OSX_PostExec(uid_t uid) { return ILibProcessPipe_JoinUserAuditSession_OSX(uid); }
int ILibProcessPipe_JoinUserAuditSession_OSX(uid_t uid)
{
	int n = proc_listallpids(NULL, 0);
	if (n <= 0) return -1;
	pid_t *pids = (pid_t*)calloc(n, sizeof(pid_t));
	if (pids == NULL) return -1;
	int got = proc_listallpids(pids, n * (int)sizeof(pid_t));
	if (got <= 0) { free(pids); return -1; }
	int count = got / (int)sizeof(pid_t);
	int rc = -1;
	// Discover all auditon-visible asids belonging to target uid;
	// prefer the LOWEST asid as the candidate. The user's primary
	// gui session is created early at login and gets a low asid
	// (typically 100002), while transient and per-app sessions get
	// higher asids (100041+, 101xxx). Picking lowest reliably lands
	// us on the primary gui session, which is where replayd is.
	au_asid_t best_asid = AU_DEFAUDITSID;
	for (int i = 0; i < count; i++)
	{
		if (pids[i] == 0) continue;
		struct auditpinfo_addr ap;
		memset(&ap, 0, sizeof(ap));
		ap.ap_pid = pids[i];
		if (auditon(A_GETPINFO_ADDR, &ap, sizeof(ap)) != 0) continue;
		if (ap.ap_auid != uid) continue;
		if (ap.ap_asid == 0 || ap.ap_asid == AU_DEFAUDITSID) continue;
		if (best_asid == AU_DEFAUDITSID || ap.ap_asid < best_asid) best_asid = ap.ap_asid;
	}
	free(pids);
	if (best_asid != AU_DEFAUDITSID && ILibProcessPipe_TryJoinAsid_OSX(best_asid) == 0) rc = 0;
	// Fallback: if auditon discovery yielded no usable asid (e.g.,
	// Tahoe's cross-session visibility filter denied the enumeration),
	// brute-force try the typical user-gui asid range from low to high.
	if (rc != 0)
	{
		for (au_asid_t a = 100002; a <= 100200; a++)
		{
			if (ILibProcessPipe_TryJoinAsid_OSX(a) == 0)
			{
				struct auditinfo_addr post;
				memset(&post, 0, sizeof(post));
				getaudit_addr(&post, sizeof(post));
				if (post.ai_auid == uid) { rc = 0; break; }
			}
		}
	}
	return rc;
}
#endif

#define CONSOLE_SCREEN_WIDTH 80
#define CONSOLE_SCREEN_HEIGHT 25

typedef struct ILibProcessPipe_Manager_Object
{
	ILibChain_Link ChainLink;
	ILibLinkedList ActivePipes;

#ifdef WIN32
	int abort;
	HANDLE updateEvent;
	HANDLE workerThread;
	DWORD workerThreadID;
	void *activeWaitHandle;
#endif
}ILibProcessPipe_Manager_Object;
struct ILibProcessPipe_PipeObject;

typedef void(*ILibProcessPipe_GenericReadHandler)(char *buffer, size_t bufferLen, size_t* bytesConsumed, void* user1, void* user2);
typedef void(*ILibProcessPipe_GenericSendOKHandler)(void* user1, void* user2);
typedef void(*ILibProcessPipe_GenericBrokenPipeHandler)(struct ILibProcessPipe_PipeObject* sender);
struct ILibProcessPipe_Process_Object; // Forward Prototype

typedef struct ILibProcessPipe_PipeObject
{
	char* buffer;
	size_t bufferSize;
	ILibTransport_MemoryOwnership bufferOwner;

	size_t readOffset, readNewOffset;
	size_t totalRead;
	int processingLoop;

	ILibProcessPipe_Manager_Object *manager;
	struct ILibProcessPipe_Process_Object* mProcess;
	ILibQueue WriteBuffer;
	void *handler;
	ILibProcessPipe_GenericBrokenPipeHandler brokenPipeHandler;
	void *user1, *user2;
#ifdef WIN32
	int cancelInProgress;
	HANDLE mPipe_Reader_ResumeEvent;
	HANDLE mPipe_ReadEnd;
	HANDLE mPipe_WriteEnd;
	OVERLAPPED *mOverlapped,*mwOverlapped;
	int inProgress;
	int closing;
	int readDispatch;
	int freeAfterRead;
	OVERLAPPED *queueOverlapped;
	void *mOverlapped_opaqueData, *user3, *user4;
#else
	int mPipe_ReadEnd, mPipe_WriteEnd;
#endif
	char *metadata;
	int PAUSED;
}ILibProcessPipe_PipeObject;



typedef struct ILibProcessPipe_Process_Object
{
	int exiting;
	unsigned int flags1, flags2;
	ILibProcessPipe_Manager_Object *parent;
#ifdef WIN32
	DWORD PID;
#else
	pid_t PID;
	int PTY;
	int reaped;
	int exitCode;
#endif
	void *userObject;
	
	ILibProcessPipe_PipeObject *stdIn;
	ILibProcessPipe_PipeObject *stdOut;
	ILibProcessPipe_PipeObject *stdErr;
	ILibProcessPipe_Process_ExitHandler exitHandler;
	char *metadata;

#ifdef WIN32
	HANDLE hProcess;
	int hProcess_needAdd;
	int disabled;
#endif
	void *chain;
}ILibProcessPipe_Process_Object;

typedef struct ILibProcessPipe_WriteData
{
	char *buffer;
	int bufferLen;
	int offset;
	ILibTransport_MemoryOwnership ownership;
}ILibProcessPipe_WriteData;

ILibProcessPipe_WriteData* ILibProcessPipe_WriteData_Create(char* buffer, int bufferLen, ILibTransport_MemoryOwnership ownership)
{
	ILibProcessPipe_WriteData* retVal;

	if ((retVal = (ILibProcessPipe_WriteData*)malloc(sizeof(ILibProcessPipe_WriteData))) == NULL) { ILIBCRITICALEXIT(254); }
	memset(retVal, 0, sizeof(ILibProcessPipe_WriteData));
	retVal->bufferLen = bufferLen;
	if (ownership == ILibTransport_MemoryOwnership_USER)
	{
		if ((retVal->buffer = (char*)malloc(bufferLen)) == NULL) { ILIBCRITICALEXIT(254); }
		memcpy_s(retVal->buffer, bufferLen, buffer, bufferLen);
		retVal->ownership = ILibTransport_MemoryOwnership_CHAIN;
	}
	else
	{
		retVal->buffer = buffer;
		retVal->ownership = ownership;
	}
	return retVal;
}
#define ILibProcessPipe_WriteData_Destroy(writeData) if (writeData->ownership == ILibTransport_MemoryOwnership_CHAIN) { free(writeData->buffer); } free(writeData);
ILibProcessPipe_Pipe ILibProcessPipe_Process_GetStdErr(ILibProcessPipe_Process p)
{
	return(((ILibProcessPipe_Process_Object*)p)->stdErr);
}
ILibProcessPipe_Pipe ILibProcessPipe_Process_GetStdOut(ILibProcessPipe_Process p)
{
	return(((ILibProcessPipe_Process_Object*)p)->stdOut);
}

#ifdef WIN32
BOOL ILibProcessPipe_Process_OnExit(void *chain, HANDLE event, ILibWaitHandle_ErrorStatus errors, void* user);
#else
void ILibProcessPipe_Process_ReadHandler(void* user);
int ILibProcessPipe_Manager_OnQuery_comparer(void *j1, void *j2)
{
	ILibProcessPipe_PipeObject *pj = (ILibProcessPipe_PipeObject*)j1;
	int fd = (int)(uintptr_t)j2;

	if (pj->mPipe_ReadEnd == fd) { return(0); }
	return(1);
}
char * ILibProcessPipe_Manager_OnQuery(void *chain, void *object, int fd, size_t *dataLen)
{
	ILibProcessPipe_Manager_Object *man = (ILibProcessPipe_Manager_Object*)object;
	char *ret = ((ILibChain_Link*)object)->MetaData;
	*dataLen = strnlen_s(((ILibChain_Link*)object)->MetaData, 1024);

	void  *node = ILibLinkedList_GetNode_Search(man->ActivePipes, ILibProcessPipe_Manager_OnQuery_comparer, (void*)(uintptr_t)fd);
	if (node != NULL)
	{
		ILibProcessPipe_PipeObject *pj = (ILibProcessPipe_PipeObject*)ILibLinkedList_GetDataFromNode(node);
		if (pj!=NULL && pj->metadata != NULL)
		{
			*dataLen = strnlen_s(pj->metadata, 1024);
			ret = pj->metadata;
		}
		else
		{
			*dataLen = 25;
			ret = "ILibProcessPipe (unknown)";
		}
	}
	return(ret);
}
void ILibProcessPipe_Manager_OnPreSelect(void* object, fd_set *readset, fd_set *writeset, fd_set *errorset, int* blocktime)
{
	ILibProcessPipe_Manager_Object *man = (ILibProcessPipe_Manager_Object*)object;
	void *node, *nextnode;
	ILibProcessPipe_PipeObject *j;

	node = ILibLinkedList_GetNode_Head(man->ActivePipes);
	while(node != NULL && (j = (ILibProcessPipe_PipeObject*)ILibLinkedList_GetDataFromNode(node)) != NULL)
	{
		nextnode = ILibLinkedList_GetNextNode(node);
		if (((int*)ILibLinkedList_GetExtendedMemory(node))[0] != 0 || (j = (ILibProcessPipe_PipeObject*)ILibLinkedList_GetDataFromNode(node)) == NULL)
		{
			ILibLinkedList_Remove(node);
			node = nextnode;
			continue;
		}
		if (ILibMemory_CanaryOK(j) && j->mPipe_ReadEnd != -1)
		{
			FD_SET(j->mPipe_ReadEnd, readset);
		}
		node = nextnode;
	}
}
void ILibProcessPipe_Manager_OnPostSelect(void* object, int slct, fd_set *readset, fd_set *writeset, fd_set *errorset)
{
	ILibProcessPipe_Manager_Object *man = (ILibProcessPipe_Manager_Object*)object;
	void *node, *nextNode;
	ILibProcessPipe_PipeObject *j;

	//if (ILibMemory_CanaryOK(((ILibChain_Link*)object)->MetaData))
	//{
	//	printf("ILibProcessPipe_Manager_PostSelect(%s)\n", ((ILibChain_Link*)object)->MetaData);
	//}

	node = ILibLinkedList_GetNode_Head(man->ActivePipes);
	while(node != NULL && (j = (ILibProcessPipe_PipeObject*)ILibLinkedList_GetDataFromNode(node)) != NULL)
	{
		nextNode = ILibLinkedList_GetNextNode(node);
		if (ILibMemory_CanaryOK(node) && ILibMemory_CanaryOK(j))
		{
			if (j->mPipe_ReadEnd != -1 && FD_ISSET(j->mPipe_ReadEnd, readset) != 0)
			{
				ILibProcessPipe_Process_ReadHandler(j);
			}
		}
		if (ILibChain_GetContinuationState(man->ChainLink.ParentChain) == ILibChain_ContinuationState_END_CONTINUE) { break; }
		node = nextNode;
	}
}
#endif
void ILibProcessPipe_Manager_OnDestroy(void *object)
{
	ILibProcessPipe_Manager_Object *man = (ILibProcessPipe_Manager_Object*)object;
	
#ifdef WIN32
	man->abort = 1;
	SetEvent(man->updateEvent);
	WaitForSingleObject(man->workerThread, INFINITE);
#endif
	ILibLinkedList_Destroy(man->ActivePipes);
}
ILibProcessPipe_Manager ILibProcessPipe_Manager_Create(void *chain)
{
	ILibProcessPipe_Manager_Object *retVal;

	if ((retVal = (ILibProcessPipe_Manager_Object*)malloc(sizeof(ILibProcessPipe_Manager_Object))) == NULL) { ILIBCRITICALEXIT(254); }
	memset(retVal, 0, sizeof(ILibProcessPipe_Manager_Object));
	retVal->ChainLink.MetaData = ILibMemory_SmartAllocate_FromString("ILibProcessPipe_Manager");
	retVal->ChainLink.ParentChain = chain;
	retVal->ActivePipes = ILibLinkedList_CreateEx(sizeof(int));

#ifndef WIN32
	retVal->ChainLink.PreSelectHandler = &ILibProcessPipe_Manager_OnPreSelect;
	retVal->ChainLink.PostSelectHandler = &ILibProcessPipe_Manager_OnPostSelect;
	retVal->ChainLink.QueryHandler = ILibProcessPipe_Manager_OnQuery;
#endif
	retVal->ChainLink.DestroyHandler = &ILibProcessPipe_Manager_OnDestroy;

	if (ILibIsChainRunning(chain) == 0)
	{
		ILibAddToChain(chain, retVal);
	}
	else
	{
		ILibChain_SafeAdd(chain, retVal);
	}
	return retVal;
}

#ifdef WIN32
static void ILibProcessPipe_CancelOperation(ILibProcessPipe_PipeObject *pipe, HANDLE handle, OVERLAPPED *operation)
{
	DWORD transferred;
	if (operation == NULL) { return; }
	if (pipe->manager != NULL && operation->hEvent != NULL)
	{
		if (operation == pipe->mOverlapped) { ILibChain_RemoveWaitHandleEx(pipe->manager->ChainLink.ParentChain, operation->hEvent, 1); }
		else { ILibChain_RemoveWaitHandle(pipe->manager->ChainLink.ParentChain, operation->hEvent); }
	}
	if (handle != NULL && handle != INVALID_HANDLE_VALUE)
	{
		CancelIoEx(handle, operation);
		// Kernel completion, not chain callback dispatch, releases the I/O storage.
		GetOverlappedResult(handle, operation, &transferred, TRUE);
	}
}
#endif
void ILibProcessPipe_FreePipe(ILibProcessPipe_Pipe pipe)
{
	ILibProcessPipe_PipeObject *pipeObject = (ILibProcessPipe_PipeObject*)pipe;
	if (!ILibMemory_CanaryOK(pipeObject)) { return; }
#ifdef WIN32
	if (pipeObject->readDispatch)
	{
		pipeObject->closing = 1;
		pipeObject->freeAfterRead = 1;
		if (pipeObject->mProcess != NULL)
		{
			if (pipeObject->mProcess->stdIn == pipeObject) { pipeObject->mProcess->stdIn = NULL; }
			if (pipeObject->mProcess->stdOut == pipeObject) { pipeObject->mProcess->stdOut = NULL; }
			if (pipeObject->mProcess->stdErr == pipeObject) { pipeObject->mProcess->stdErr = NULL; }
			pipeObject->mProcess = NULL;
		}
		return;
	}
#endif
	ILibMemory_Free(pipeObject->metadata);
#ifdef WIN32
	pipeObject->closing = 1;
	ILibProcessPipe_CancelOperation(pipeObject, pipeObject->mPipe_ReadEnd, pipeObject->mOverlapped);
	ILibProcessPipe_CancelOperation(pipeObject, pipeObject->mPipe_WriteEnd, pipeObject->mwOverlapped);
	ILibProcessPipe_CancelOperation(pipeObject, pipeObject->mPipe_WriteEnd, pipeObject->queueOverlapped);
	if (pipeObject->queueOverlapped != NULL)
	{
		CloseHandle(pipeObject->queueOverlapped->hEvent);
		free(pipeObject->queueOverlapped);
	}
	if (pipeObject->mPipe_ReadEnd != NULL) 
	{
		CloseHandle(pipeObject->mPipe_ReadEnd);
	}
	if (pipeObject->mPipe_WriteEnd != NULL && pipeObject->mPipe_WriteEnd != pipeObject->mPipe_ReadEnd) 
	{
		CloseHandle(pipeObject->mPipe_WriteEnd); 
	}
	if (pipeObject->mOverlapped != NULL) 
	{
		ILibChain_RemoveWaitHandle(pipeObject->manager->ChainLink.ParentChain, pipeObject->mOverlapped->hEvent);
		CloseHandle(pipeObject->mOverlapped->hEvent); free(pipeObject->mOverlapped);
	}
	if (pipeObject->mwOverlapped != NULL) 
	{
		if (pipeObject->mwOverlapped->hEvent != NULL)
		{
			ILibChain_RemoveWaitHandle(pipeObject->manager->ChainLink.ParentChain, pipeObject->mwOverlapped->hEvent);
			CloseHandle(pipeObject->mwOverlapped->hEvent);
		}
		free(pipeObject->mwOverlapped);
	}
	if (pipeObject->mPipe_Reader_ResumeEvent != NULL) { CloseHandle(pipeObject->mPipe_Reader_ResumeEvent); }
	if (pipeObject->buffer != NULL && pipeObject->bufferOwner == ILibTransport_MemoryOwnership_CHAIN) { free(pipeObject->buffer); pipeObject->buffer = NULL; }
#else
	if (pipeObject->manager != NULL)
	{
		void *node = ILibLinkedList_GetNode_Search(pipeObject->manager->ActivePipes, NULL, pipeObject);
		if (node != NULL)
		{
			ILibLinkedList_Remove(node);
		}
	}
	if (pipeObject->mPipe_ReadEnd != -1) { close(pipeObject->mPipe_ReadEnd); }
	if (pipeObject->mPipe_WriteEnd != -1 && pipeObject->mPipe_WriteEnd != pipeObject->mPipe_ReadEnd) { close(pipeObject->mPipe_WriteEnd); }
	if (pipeObject->buffer != NULL) { free(pipeObject->buffer); }
#endif

	if (pipeObject->WriteBuffer != NULL)
	{
		ILibProcessPipe_WriteData* data;
		while ((data = (ILibProcessPipe_WriteData*)ILibQueue_DeQueue(pipeObject->WriteBuffer)) != NULL)
		{
			ILibProcessPipe_WriteData_Destroy(data);
		}
		ILibQueue_Destroy(pipeObject->WriteBuffer);
	}
	if (pipeObject->mProcess != NULL)
	{
		if (pipeObject->mProcess->stdIn == pipeObject) { pipeObject->mProcess->stdIn = NULL; }
		if (pipeObject->mProcess->stdOut == pipeObject) { pipeObject->mProcess->stdOut = NULL; }
		if (pipeObject->mProcess->stdErr == pipeObject) { pipeObject->mProcess->stdErr = NULL; }
	}
	ILibMemory_Free(pipeObject);
}

#ifdef WIN32
int ILibProcessPipe_PipeObject_DisableInherit(HANDLE* h)
{
	HANDLE replacement;
	if (!DuplicateHandle(GetCurrentProcess(), *h, GetCurrentProcess(), &replacement, 0, FALSE, DUPLICATE_SAME_ACCESS)) { return(0); }
	CloseHandle(*h);
	*h = replacement;
	return(1);
}
#endif

#ifdef WIN32
ILibProcessPipe_Pipe ILibProcessPipe_Pipe_CreateFromExistingWithExtraMemory(ILibProcessPipe_Manager manager, HANDLE existingPipe, ILibProcessPipe_Pipe_ReaderHandleType handleType, int extraMemorySize)
#else
ILibProcessPipe_Pipe ILibProcessPipe_Pipe_CreateFromExistingWithExtraMemory(ILibProcessPipe_Manager manager, int existingPipe, int extraMemorySize)
#endif
{
	ILibProcessPipe_PipeObject* retVal = NULL;

	retVal = ILibMemory_SmartAllocateEx(sizeof(ILibProcessPipe_PipeObject), extraMemorySize);
	retVal->manager = (ILibProcessPipe_Manager_Object*)manager;

#ifdef WIN32
	if (handleType == ILibProcessPipe_Pipe_ReaderHandleType_Overlapped)
	{
		retVal->mOverlapped = (OVERLAPPED*)calloc(1, sizeof(OVERLAPPED));
		if (retVal->mOverlapped == NULL || (retVal->mOverlapped->hEvent = CreateEvent(NULL, TRUE, FALSE, NULL)) == NULL)
		{
			free(retVal->mOverlapped);
			ILibMemory_Free(retVal);
			return(NULL);
		}
	}
#else
	fcntl(existingPipe, F_SETFL, O_NONBLOCK);
#endif

	retVal->mPipe_ReadEnd = existingPipe;
	retVal->mPipe_WriteEnd = existingPipe;
	return retVal;
}

void ILibProcessPipe_Pipe_SetBrokenPipeHandler(ILibProcessPipe_Pipe targetPipe, ILibProcessPipe_Pipe_BrokenPipeHandler handler)
{
	if (ILibMemory_CanaryOK(targetPipe)) { ((ILibProcessPipe_PipeObject*)targetPipe)->brokenPipeHandler = (ILibProcessPipe_GenericBrokenPipeHandler)handler; }
}

static ILibProcessPipe_PipeObject* ILibProcessPipe_CreatePipeDirectional(ILibProcessPipe_Manager manager, int pipeBufferSize, ILibProcessPipe_GenericBrokenPipeHandler brokenPipeHandler, int extraMemorySize, int parentWrites)
{
	ILibProcessPipe_PipeObject* retVal = NULL;
#ifdef WIN32
	unsigned char random[16];
	unsigned int attempt, i;
	DWORD error = ERROR_SUCCESS;
	char pipeName[64];
	HANDLE server;
	SECURITY_ATTRIBUTES saAttr;
#else
	int fd[2];
#endif

	retVal = (ILibProcessPipe_PipeObject*)ILibMemory_SmartAllocateEx(sizeof(ILibProcessPipe_PipeObject), extraMemorySize);
	retVal->brokenPipeHandler = brokenPipeHandler;
	retVal->manager = (ILibProcessPipe_Manager_Object*)manager;

#ifdef WIN32
	saAttr.nLength = sizeof(SECURITY_ATTRIBUTES);
	saAttr.bInheritHandle = TRUE;
	saAttr.lpSecurityDescriptor = NULL;
	for (attempt = 0; attempt < 8; ++attempt)
	{
#ifdef ILIB_PROCESSPIPE_TESTING
		if (GetEnvironmentVariableA("ILIB_PROCESSPIPE_FAIL_RNG", NULL, 0) != 0) { error = ERROR_GEN_FAILURE; goto pipe_failed; }
#endif
		if (BCryptGenRandom(NULL, random, sizeof(random), BCRYPT_USE_SYSTEM_PREFERRED_RNG) < 0) { error = ERROR_GEN_FAILURE; goto pipe_failed; }
		strcpy_s(pipeName, sizeof(pipeName), "\\\\.\\pipe\\meshagent-");
		for (i = 0; i < sizeof(random); ++i) { sprintf_s(pipeName + 19 + i * 2, sizeof(pipeName) - 19 - i * 2, "%02x", random[i]); }
		server = CreateNamedPipeA(pipeName, FILE_FLAG_FIRST_PIPE_INSTANCE | FILE_FLAG_OVERLAPPED | (parentWrites ? PIPE_ACCESS_OUTBOUND : PIPE_ACCESS_INBOUND), PIPE_TYPE_BYTE, 1, pipeBufferSize, pipeBufferSize, 0, &saAttr);
		if (server != INVALID_HANDLE_VALUE) { break; }
		error = GetLastError();
		if (error != ERROR_ACCESS_DENIED) { goto pipe_failed; }
	}
	if (server == INVALID_HANDLE_VALUE) { goto pipe_failed; }
	if (parentWrites) { retVal->mPipe_WriteEnd = server; }
	else { retVal->mPipe_ReadEnd = server; }
#ifdef ILIB_PROCESSPIPE_TESTING
	if (GetEnvironmentVariableA("ILIB_PROCESSPIPE_FAIL_CREATE", NULL, 0) != 0) { error = ERROR_ACCESS_DENIED; goto pipe_failed; }
#endif
	server = CreateFileA(pipeName, parentWrites ? GENERIC_READ : GENERIC_WRITE, 0, &saAttr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
	if (server == INVALID_HANDLE_VALUE) { error = GetLastError(); goto pipe_failed; }
	if (parentWrites) { retVal->mPipe_ReadEnd = server; }
	else { retVal->mPipe_WriteEnd = server; }
	retVal->mOverlapped = (OVERLAPPED*)calloc(1, sizeof(OVERLAPPED));
	if (retVal->mOverlapped == NULL) { error = ERROR_NOT_ENOUGH_MEMORY; goto pipe_failed; }
	retVal->mOverlapped->hEvent = CreateEvent(NULL, TRUE, FALSE, NULL);
	if (retVal->mOverlapped->hEvent == NULL) { error = GetLastError(); goto pipe_failed; }
	if (parentWrites)
	{
		retVal->queueOverlapped = retVal->mOverlapped;
		retVal->mOverlapped = NULL;
	}
	goto pipe_created;
pipe_failed:
	ILibProcessPipe_FreePipe(retVal);
	SetLastError(error);
	return(NULL);
pipe_created:
#else
	if(pipe(fd)==0) 
	{
		fcntl(fd[0], F_SETFL, O_NONBLOCK); 
		fcntl(fd[1], F_SETFL, O_NONBLOCK);
		retVal->mPipe_ReadEnd = fd[0];
		retVal->mPipe_WriteEnd = fd[1];
	}
#endif
	
	return retVal;
}

ILibProcessPipe_PipeObject* ILibProcessPipe_CreatePipe(ILibProcessPipe_Manager manager, int pipeBufferSize, ILibProcessPipe_GenericBrokenPipeHandler brokenPipeHandler, int extraMemorySize)
{
	return(ILibProcessPipe_CreatePipeDirectional(manager, pipeBufferSize, brokenPipeHandler, extraMemorySize, 0));
}

void ILibProcessPipe_Process_Destroy(ILibProcessPipe_Process_Object *p)
{
	if (!ILibMemory_CanaryOK(p)) { return; }

	if (p->exiting != 0) { return; }
#ifndef WIN32
	ILibLifeTime_Remove(ILibGetBaseTimer(p->parent->ChainLink.ParentChain), p);
#endif
	if (p->stdIn != NULL) { ILibProcessPipe_FreePipe(p->stdIn); }
	if (p->stdOut != NULL) { ILibProcessPipe_FreePipe(p->stdOut); }
	if (p->stdErr != NULL) { ILibProcessPipe_FreePipe(p->stdErr); }
	if (p->metadata != NULL) { ILibMemory_Free(p->metadata); }
#ifdef WIN32
	if (p->hProcess != NULL) { CloseHandle(p->hProcess); }
#endif
	ILibMemory_Free(p);
}
#ifndef WIN32
void ILibProcessPipe_Process_BrokenPipeSink_DestroyHandler(void *object)
{
	ILibProcessPipe_Process_Object *p = (ILibProcessPipe_Process_Object*)object;
	if (!p->reaped)
	{
		int status;
		pid_t result = waitpid(p->PID, &status, WNOHANG);
		if (result == 0 || (result < 0 && errno == EINTR))
		{
			// Closing stdout does not imply the child has finished writing stderr.
			ILibLifeTime_AddEx(ILibGetBaseTimer(p->parent->ChainLink.ParentChain), p, 50, ILibProcessPipe_Process_BrokenPipeSink_DestroyHandler, NULL);
			return;
		}
		p->reaped = 1;
		p->exitCode = result < 0 ? -1 : (WIFEXITED(status) ? WEXITSTATUS(status) : 128 + WTERMSIG(status));
	}
	if (p->stdOut != NULL && !p->stdOut->PAUSED) { ILibProcessPipe_Process_ReadHandler(p->stdOut); }
	if (p->stdErr != NULL && !p->stdErr->PAUSED) { ILibProcessPipe_Process_ReadHandler(p->stdErr); }
	if (p->exitHandler != NULL) { p->exitHandler(p, p->exitCode, p->userObject); }
	p->exiting = 0;
	ILibProcessPipe_Process_Destroy(p);
}
void ILibProcessPipe_Process_CheckExit(ILibProcessPipe_Process process)
{
	ILibProcessPipe_Process_Object *p = (ILibProcessPipe_Process_Object*)process;
	if (ILibMemory_CanaryOK(p) && !p->exiting)
	{
		p->exiting = 1;
		ILibLifeTime_Add(ILibGetBaseTimer(p->parent->ChainLink.ParentChain), p, 0, ILibProcessPipe_Process_BrokenPipeSink_DestroyHandler, NULL);
	}
}
void ILibProcessPipe_Process_BrokenPipeSink(ILibProcessPipe_Pipe sender)
{
	if (ILibIsRunningOnChainThread(((ILibProcessPipe_PipeObject*)sender)->manager->ChainLink.ParentChain) != 0)
	{
		ILibProcessPipe_Process_CheckExit(((ILibProcessPipe_PipeObject*)sender)->mProcess);
	}
}
#endif

void ILibProcessPipe_Process_SoftKill(ILibProcessPipe_Process p)
{
	ILibProcessPipe_Process_Object* j = (ILibProcessPipe_Process_Object*)p;
	if (!ILibMemory_CanaryOK(p)) { return; }

#ifdef WIN32
	TerminateProcess(j->hProcess, 1067);
#else
	int code;
	pid_t result;
	if (!j->reaped)
	{
		kill(j->PID, SIGKILL);
		do { result = waitpid(j->PID, &code, 0); } while (result < 0 && errno == EINTR);
		j->reaped = 1;
		j->exitCode = result < 0 ? -1 : (WIFEXITED(code) ? WEXITSTATUS(code) : 128 + WTERMSIG(code));
	}
#endif
}

void ILibProcessPipe_Process_HardKill(ILibProcessPipe_Process p)
{
	if (!ILibMemory_CanaryOK(p)) { return; }

	ILibProcessPipe_Process_SoftKill(p);
	ILibProcessPipe_Process_Destroy(p);
}



#if defined(_FREEBSD)
// Local replacement for libutil's forkpty()
// Same interface as the real forkpty(): opens a pty pair, forks, and in the child makes the slave
// side its controlling terminal on fd 0/1/2. Returns the child's pid to the parent
// (with *amaster set to the master fd, matching forkpty()'s out-param), 0 to the
// child, or -1 with errno set on failure.
static pid_t ILibProcessPipe_ForkPTY_BSD(int *amaster, struct termios *termp, struct winsize *winp)
{
	int master, slave;
	char slaveName[128];
	pid_t pid;

	if ((master = posix_openpt(O_RDWR | O_NOCTTY)) < 0) { return(-1); }
	if (grantpt(master) != 0 || unlockpt(master) != 0) { close(master); return(-1); }
#ifdef _OPENBSD
	// OpenBSD has no ptsname_r() -- libc exports only ptsname(), and <stdlib.h>
	// declares just "char *ptsname(int)". It returns a pointer to static storage,
	// which is safe here only because the name is copied out immediately below,
	// before anything else can call ptsname() on this thread.
	{
		char *nm = ptsname(master);
		if (nm == NULL) { close(master); return(-1); }
		if (strnlen_s(nm, sizeof(slaveName)) >= sizeof(slaveName)) { close(master); errno = ENAMETOOLONG; return(-1); }
		strcpy_s(slaveName, sizeof(slaveName), nm);
	}
#else
	if (ptsname_r(master, slaveName, sizeof(slaveName)) != 0) { close(master); return(-1); }
#endif
	if ((slave = open(slaveName, O_RDWR | O_NOCTTY)) < 0) { close(master); return(-1); }

	if ((pid = fork()) < 0)
	{
		int e = errno;
		close(slave); close(master);
		errno = e;
		return(-1);
	}
	if (pid == 0)
	{
		// Child: master is of no use here, only the slave side is inherited.
		close(master);
		if (setsid() < 0) { _exit(1); }
		if (ioctl(slave, TIOCSCTTY, (char*)NULL) < 0) { _exit(1); }
		if (termp != NULL) { tcsetattr(slave, TCSANOW, termp); }
		if (winp != NULL) { ioctl(slave, TIOCSWINSZ, winp); }
		dup2(slave, STDIN_FILENO);
		dup2(slave, STDOUT_FILENO);
		dup2(slave, STDERR_FILENO);
		if (slave > STDERR_FILENO) { close(slave); }
		return(0);
	}
	// Parent: the slave is only needed by the child.
	close(slave);
	*amaster = master;
	return(pid);
}
#define forkpty(amaster, name, termp, winp) ILibProcessPipe_ForkPTY_BSD(amaster, termp, winp)
#endif

#ifdef WIN32
static WCHAR *ILibProcessPipe_ToWide(const char *text)
{
	int count;
	WCHAR *wide;
	if (text == NULL || (count = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text, -1, NULL, 0)) <= 0 || count > 32767) { return(NULL); }
	wide = (WCHAR*)malloc(count * sizeof(WCHAR));
	if (wide == NULL) { return(NULL); }
	if (MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text, -1, wide, count) != count) { free(wide); return(NULL); }
	return(wide);
}
static WCHAR *ILibProcessPipe_EncodeArguments(char * const *arguments)
{
	size_t length = 0, position, slashes, i, repeat;
	int pass, quote;
	const char *cursor;
	char *encoded = NULL;
	WCHAR *result;
	for (pass = 0; pass < 2; ++pass)
	{
		position = 0;
#define ILIB_ARG_CHAR(c) do { if (position >= 131068) { free(encoded); return(NULL); } if (encoded != NULL) { encoded[position] = (c); } ++position; } while (0)
		for (i = 0; arguments[i] != NULL; ++i)
		{
			if (i != 0) { ILIB_ARG_CHAR(' '); }
			cursor = arguments[i];
			quote = *cursor == 0 || strpbrk(cursor, " \t\n\v\"") != NULL;
			if (quote) { ILIB_ARG_CHAR('"'); }
			while (*cursor != 0)
			{
				slashes = 0;
				while (*cursor == '\\') { ++slashes; ++cursor; }
				repeat = slashes;
				if (quote && (*cursor == '"' || *cursor == 0)) { repeat *= 2; }
				while (repeat-- != 0) { ILIB_ARG_CHAR('\\'); }
				if (*cursor == 0) { break; }
				if (*cursor == '"') { ILIB_ARG_CHAR('\\'); }
				ILIB_ARG_CHAR(*cursor);
				++cursor;
			}
			if (quote) { ILIB_ARG_CHAR('"'); }
		}
		if (pass == 0)
		{
			length = position;
			encoded = (char*)malloc(length + 1);
			if (encoded == NULL) { return(NULL); }
		}
	}
#undef ILIB_ARG_CHAR
	encoded[length] = 0;
	result = ILibProcessPipe_ToWide(encoded);
	free(encoded);
	return(result);
}
#endif

ILibProcessPipe_Process ILibProcessPipe_Manager_SpawnProcessEx4(ILibProcessPipe_Manager pipeManager, char* target, char* const* parameters, ILibProcessPipe_SpawnTypes spawnType, void *sid, void *envvars, int extraMemorySize)
{
	ILibProcessPipe_Process_Object* retVal = NULL;
	int needSetSid = ((spawnType & ILibProcessPipe_SpawnTypes_POSIX_DETACHED) == ILibProcessPipe_SpawnTypes_POSIX_DETACHED);
	if (needSetSid != 0) { spawnType ^= ILibProcessPipe_SpawnTypes_POSIX_DETACHED; }

#ifdef WIN32
	STARTUPINFOEXW info = { 0 };
	PROCESS_INFORMATION processInfo = { 0 };
	DWORD sessionId = 0, error = ERROR_SUCCESS;
	DWORD creationFlags = CREATE_UNICODE_ENVIRONMENT | CREATE_NO_WINDOW;
	HANDLE token = NULL, userToken = NULL, procHandle = NULL, inherited[3];
	WCHAR *wideTarget = NULL, *commandLine = NULL;
	void *ownedEnvironment = NULL;
	SIZE_T attributeSize = 0;
	BOOL spawned = FALSE, attributesInitialized = FALSE;
	char *fallbackArguments[2] = { target, NULL };
	int rawCommand = (spawnType & ILibProcessPipe_SpawnTypes_WINDOWS_RAW_COMMAND) != 0;
	spawnType &= ~ILibProcessPipe_SpawnTypes_WINDOWS_RAW_COMMAND;
	switch (spawnType)
	{
		case ILibProcessPipe_SpawnTypes_DEFAULT:
		case ILibProcessPipe_SpawnTypes_DETACHED:
		case ILibProcessPipe_SpawnTypes_USER:
		case ILibProcessPipe_SpawnTypes_WINLOGON:
		case ILibProcessPipe_SpawnTypes_SPECIFIED_USER:
			break;
		default:
			SetLastError(ERROR_INVALID_PARAMETER);
			return(NULL);
	}
	if (spawnType != ILibProcessPipe_SpawnTypes_SPECIFIED_USER && spawnType != ILibProcessPipe_SpawnTypes_DEFAULT && spawnType != ILibProcessPipe_SpawnTypes_DETACHED && (sessionId = WTSGetActiveConsoleSessionId()) == 0xFFFFFFFF) { return(NULL); } // No session attached to console, but requested to execute as logged in user
	if (spawnType != ILibProcessPipe_SpawnTypes_DEFAULT && spawnType != ILibProcessPipe_SpawnTypes_DETACHED)
	{
		procHandle = GetCurrentProcess();
		if (OpenProcessToken(procHandle, TOKEN_DUPLICATE, &token) == 0) { ILIBMARKPOSITION(2); return(NULL); }
		if (DuplicateTokenEx(token, MAXIMUM_ALLOWED, 0, SecurityImpersonation, TokenPrimary, &userToken) == 0) { CloseHandle(token); ILIBMARKPOSITION(2); return(NULL); }
		// The KVM alternates with WINLOGON when it restarts its child, which has to stay in the session the viewer picked. 0 and -1 still mean the console session.
		if ((spawnType == ILibProcessPipe_SpawnTypes_SPECIFIED_USER) || ((spawnType == ILibProcessPipe_SpawnTypes_WINLOGON) && ((intptr_t)sid > 0))) { sessionId = (DWORD)(uint64_t)sid; }
		if (SetTokenInformation(userToken, (TOKEN_INFORMATION_CLASS)TokenSessionId, &sessionId, sizeof(sessionId)) == 0) { CloseHandle(token); CloseHandle(userToken); ILIBMARKPOSITION(2); return(NULL); }
		if (spawnType == ILibProcessPipe_SpawnTypes_WINLOGON) { info.StartupInfo.lpDesktop = L"Winsta0\\Winlogon"; }
	}
	wideTarget = ILibProcessPipe_ToWide(target);
	if (rawCommand)
	{
		if (parameters == NULL || parameters[0] == NULL || parameters[1] != NULL) { SetLastError(ERROR_INVALID_PARAMETER); goto spawn_failed; }
		commandLine = ILibProcessPipe_ToWide(parameters[0]);
	}
	else
	{
		commandLine = ILibProcessPipe_EncodeArguments(parameters != NULL && parameters[0] != NULL ? parameters : fallbackArguments);
	}
	if (wideTarget == NULL || commandLine == NULL) { SetLastError(ERROR_INVALID_PARAMETER); goto spawn_failed; }
#else
	pid_t pid;
#endif

	retVal = (ILibProcessPipe_Process_Object*)ILibMemory_SmartAllocate(sizeof(ILibProcessPipe_Process_Object));
	if (spawnType != ILibProcessPipe_SpawnTypes_DETACHED)
	{
		retVal->stdErr = ILibProcessPipe_CreatePipe(pipeManager, 4096, NULL, extraMemorySize);
#ifdef WIN32
		if (retVal->stdErr == NULL) { goto spawn_failed; }
#endif
		retVal->stdErr->mProcess = retVal;
	}
	retVal->parent = (ILibProcessPipe_Manager_Object*)pipeManager;
	retVal->chain = retVal->parent->ChainLink.ParentChain;
#ifdef WIN32
	info.StartupInfo.cb = sizeof(STARTUPINFOEXW);
	creationFlags |= EXTENDED_STARTUPINFO_PRESENT;
	if (needSetSid != 0) { creationFlags |= DETACHED_PROCESS | CREATE_NEW_PROCESS_GROUP; }
	if (spawnType != ILibProcessPipe_SpawnTypes_DETACHED)
	{
		retVal->stdIn = ILibProcessPipe_CreatePipeDirectional(pipeManager, 4096, NULL, extraMemorySize, 1);
		if (retVal->stdIn == NULL) { goto spawn_failed; }
		retVal->stdIn->mProcess = retVal;
		retVal->stdOut = ILibProcessPipe_CreatePipe(pipeManager, 4096, NULL, extraMemorySize);
		if (retVal->stdOut == NULL) { goto spawn_failed; }
		retVal->stdOut->mProcess = retVal;

		if (!ILibProcessPipe_PipeObject_DisableInherit(&(retVal->stdIn->mPipe_WriteEnd)) ||
			!ILibProcessPipe_PipeObject_DisableInherit(&(retVal->stdOut->mPipe_ReadEnd)) ||
			!ILibProcessPipe_PipeObject_DisableInherit(&(retVal->stdErr->mPipe_ReadEnd))) { goto spawn_failed; }
		info.StartupInfo.hStdError = inherited[0] = retVal->stdErr->mPipe_WriteEnd;
		info.StartupInfo.hStdInput = inherited[1] = retVal->stdIn->mPipe_ReadEnd;
		info.StartupInfo.hStdOutput = inherited[2] = retVal->stdOut->mPipe_WriteEnd;
		info.StartupInfo.dwFlags |= STARTF_USESTDHANDLES;
		InitializeProcThreadAttributeList(NULL, 1, 0, &attributeSize);
		info.lpAttributeList = (LPPROC_THREAD_ATTRIBUTE_LIST)malloc(attributeSize);
		if (info.lpAttributeList == NULL) { SetLastError(ERROR_NOT_ENOUGH_MEMORY); goto spawn_failed; }
		if (!InitializeProcThreadAttributeList(info.lpAttributeList, 1, 0, &attributeSize)) { goto spawn_failed; }
		attributesInitialized = TRUE;
		if (!UpdateProcThreadAttribute(info.lpAttributeList, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, inherited, sizeof(inherited), NULL, NULL)) { goto spawn_failed; }
	}

	if (envvars != NULL)
	{
		WCHAR *wideEnv;
		int tmpCnt;
		int envCount = 0;
		void *envCurrent = envvars;
		while (envCurrent != NULL && ((char**)envCurrent)[0] != NULL)
		{
			envCount += (ILibUTF8ToWideCount(((char**)envCurrent)[0]) + ILibUTF8ToWideCount(((char**)envCurrent)[1]) + ILibUTF8ToWideCount("="));
			envCurrent = (void*)((char*)envCurrent + 2 * sizeof(char*));
		}
		wideEnv = (WCHAR*)ILibMemory_SmartAllocate(2 * (envCount + 2));
		tmpCnt = 0;

		envCurrent = envvars;
		while (envCurrent != NULL && ((char**)envCurrent)[0] != NULL)
		{
			tmpCnt += (ILibUTF8ToWideCountEx(((char**)envCurrent)[0], wideEnv + tmpCnt, (int)ILibMemory_Size(wideEnv) / 2) - 1);
			tmpCnt += (ILibUTF8ToWideCountEx("=", wideEnv + tmpCnt, ((int)ILibMemory_Size(wideEnv) / 2) - tmpCnt) - 1);
			tmpCnt += ILibUTF8ToWideCountEx(((char**)envCurrent)[1], wideEnv + tmpCnt, ((int)ILibMemory_Size(wideEnv) / 2) - tmpCnt);
			envCurrent = (void*)((char*)envCurrent + 2 * sizeof(char*));
		}
		envvars = ownedEnvironment = wideEnv;
	}


	switch (spawnType)
	{
		case ILibProcessPipe_SpawnTypes_DEFAULT:
		case ILibProcessPipe_SpawnTypes_DETACHED:
			spawned = CreateProcessW(wideTarget, commandLine, NULL, NULL, spawnType != ILibProcessPipe_SpawnTypes_DETACHED, creationFlags, envvars, NULL, &info.StartupInfo, &processInfo);
			break;
		case ILibProcessPipe_SpawnTypes_USER:
		case ILibProcessPipe_SpawnTypes_WINLOGON:
		case ILibProcessPipe_SpawnTypes_SPECIFIED_USER:
			spawned = CreateProcessAsUserW(userToken, wideTarget, commandLine, NULL, NULL, TRUE, creationFlags, envvars, NULL, &info.StartupInfo, &processInfo);
			break;
		default:
			SetLastError(ERROR_INVALID_PARAMETER);
			break;
	}
spawn_failed:
	error = GetLastError();
	if (attributesInitialized) { DeleteProcThreadAttributeList(info.lpAttributeList); }
	free(info.lpAttributeList);
	free(wideTarget);
	free(commandLine);
	if (ownedEnvironment != NULL) { ILibMemory_Free(ownedEnvironment); }
	if (token != NULL) { CloseHandle(token); token = NULL; }
	if (userToken != NULL) { CloseHandle(userToken); userToken = NULL; }
	if (!spawned)
	{
		if (retVal != NULL) { ILibProcessPipe_Process_Destroy(retVal); }
		SetLastError(error);
		return(NULL);
	}
	if (spawnType != ILibProcessPipe_SpawnTypes_DETACHED)
	{
		CloseHandle(retVal->stdOut->mPipe_WriteEnd);	retVal->stdOut->mPipe_WriteEnd = NULL;
		CloseHandle(retVal->stdErr->mPipe_WriteEnd);	retVal->stdErr->mPipe_WriteEnd = NULL;
		CloseHandle(retVal->stdIn->mPipe_ReadEnd);		retVal->stdIn->mPipe_ReadEnd = NULL;
	}
	retVal->hProcess = processInfo.hProcess;
	if (processInfo.hThread != NULL) CloseHandle(processInfo.hThread);
	retVal->PID = processInfo.dwProcessId;
	
	if (token != NULL) { CloseHandle(token); token = NULL; }
	if (userToken != NULL) { CloseHandle(userToken); userToken = NULL; }
#else
	int UID = (int)(uint64_t)(ILibPtrCAST)sid;
	sigset_t sset;
	sigset_t *set = NULL;
	char **vars = NULL;
	if (envvars != NULL)
	{
		int i, z, vlen = 0;
		for (i = 0; ((char**)envvars)[i] != NULL; i += 2)
		{
			vlen += (strnlen_s(((char**)envvars)[i], sizeof(ILibScratchPad2)) + 2 + strnlen_s(((char**)envvars)[i + 1], sizeof(ILibScratchPad2)));
		}
		vars = (char**)ILibMemory_SmartAllocateEx(((i / 2) + 1) * sizeof(char*), vlen + sizeof(int));
		((int*)ILibMemory_Extra(vars))[0] = sizeof(int);
		for (i = 0; ((char**)envvars)[i] != NULL; i += 2)
		{
			z = ((int*)ILibMemory_Extra(vars))[0];
			vars[i / 2] = (char*)ILibMemory_Extra(vars) + z;
			z += sprintf_s((char*)ILibMemory_Extra(vars) + z, ILibMemory_ExtraSize(vars) - z, "%s=%s", ((char**)envvars)[i], ((char**)envvars)[i + 1]);
			++z;
			((int*)ILibMemory_Extra(vars))[0] = z;
		}
	}

	if (spawnType == ILibProcessPipe_SpawnTypes_TERM)
	{
		int pipe;
		struct winsize w;
		struct termios tios;
		char **options = (char**)envvars;
		int flags = 0;
		memset(&tios, 0, sizeof(tios));

		w.ws_row = CONSOLE_SCREEN_HEIGHT;
		w.ws_col = CONSOLE_SCREEN_WIDTH;
		w.ws_xpixel = 0;
		w.ws_ypixel = 0;


		while (options != NULL && options[0] != NULL)
		{
			if (strcasecmp("LINES", options[0]) == 0)
			{
				w.ws_row = ILib_atoi2_uint16(options[1], 0);
			}
			else if (strcasecmp("COLUMNS", options[0]) == 0)
			{
				w.ws_col = ILib_atoi2_uint16(options[1], 0);
			}	
			else if (strcasecmp("c_iflag", options[0]) == 0)
			{
				flags = 1;
				tios.c_iflag = (tcflag_t)ILib_atoi2_uint32(options[1], 0);
			}
			else if (strcasecmp("c_oflag", options[0]) == 0)
			{
				flags = 1;
				tios.c_oflag = (tcflag_t)ILib_atoi2_uint32(options[1], 0);
			}
			else if (strcasecmp("c_cflag", options[0]) == 0)
			{
				flags = 1;
				tios.c_cflag = (tcflag_t)ILib_atoi2_uint32(options[1], 0);
			}
			else if (strcasecmp("c_lflag", options[0]) == 0)
			{
				flags = 1;
				tios.c_lflag = (tcflag_t)ILib_atoi2_uint32(options[1], 0);
			}

			options += 2;
		}



		pid = forkpty(&pipe, NULL, flags == 0 ? NULL : &tios, &w);
		if (pid > 0)
		{
			retVal->PTY = pipe;
			retVal->stdIn = ILibProcessPipe_Pipe_CreateFromExistingWithExtraMemory(pipeManager, pipe, extraMemorySize);
			retVal->stdOut = ILibProcessPipe_Pipe_CreateFromExistingWithExtraMemory(pipeManager, pipe, extraMemorySize);

			retVal->stdIn->mProcess = retVal;
			ILibProcessPipe_Pipe_SetBrokenPipeHandler(retVal->stdOut, ILibProcessPipe_Process_BrokenPipeSink);
			retVal->stdOut->mProcess = retVal;
		}
	}
	else
	{
		if (spawnType != ILibProcessPipe_SpawnTypes_DETACHED)
		{
			retVal->stdIn = ILibProcessPipe_CreatePipe(pipeManager, 4096, NULL, extraMemorySize);
			retVal->stdIn->mProcess = retVal;
			retVal->stdOut = ILibProcessPipe_CreatePipe(pipeManager, 4096, (ILibProcessPipe_GenericBrokenPipeHandler)ILibProcessPipe_Process_BrokenPipeSink, extraMemorySize);
			retVal->stdOut->mProcess = retVal;
		}
#ifdef __APPLE__
		// Use fork() not vfork() on macOS — child needs to call
		// proc_listallpids / audit_session_join APIs to join the
		// console user's audit session before exec, which are
		// forbidden in vfork-child context (POSIX requires
		// execve/_exit only in vfork children).
		pid = fork();
#else
		set = &sset;
		ILibVForkPrepareSignals_Parent_Init(set);
		pid = vfork();
#endif
	}
	if (pid < 0)
	{
		if (set != NULL) { ILibVForkPrepareSignals_Parent_Finished(set); }
		if (spawnType != ILibProcessPipe_SpawnTypes_DETACHED)
		{
			ILibProcessPipe_FreePipe(retVal->stdErr);
			ILibProcessPipe_FreePipe(retVal->stdOut);
			ILibProcessPipe_FreePipe(retVal->stdIn);
		}
		ILibMemory_Free(vars);
		ILibMemory_Free(retVal);
		return(NULL);
	}
	if (pid == 0)
	{
		if (set != NULL)
		{
			ILibVForkPrepareSignals_Child();
		}
		if (spawnType != ILibProcessPipe_SpawnTypes_DETACHED && spawnType != ILibProcessPipe_SpawnTypes_TERM)
		{
			close(retVal->stdErr->mPipe_ReadEnd); //close read end of stderr pipe
			dup2(retVal->stdErr->mPipe_WriteEnd, STDERR_FILENO);
			close(retVal->stdErr->mPipe_WriteEnd);
		}
		if (spawnType == ILibProcessPipe_SpawnTypes_TERM)
		{
			putenv("TERM=xterm-256color");
			close(retVal->stdErr->mPipe_ReadEnd); //close read end of stderr pipe
		}
		else
		{
			if (spawnType != ILibProcessPipe_SpawnTypes_DETACHED)
			{
				close(retVal->stdIn->mPipe_WriteEnd); //close write end of stdin pipe
				close(retVal->stdOut->mPipe_ReadEnd); //close read end of stdout pipe

				dup2(retVal->stdIn->mPipe_ReadEnd, STDIN_FILENO);
				dup2(retVal->stdOut->mPipe_WriteEnd, STDOUT_FILENO);

				close(retVal->stdIn->mPipe_ReadEnd);
				close(retVal->stdOut->mPipe_WriteEnd);

				int f = fcntl(STDIN_FILENO, F_GETFL);
				f &= ~O_NONBLOCK;
				fcntl(STDIN_FILENO, F_SETFL, f);

				f = fcntl(STDOUT_FILENO, F_GETFL);
				f &= ~O_NONBLOCK;
				fcntl(STDOUT_FILENO, F_SETFL, f);
			}
		}
		if (UID != -1 && UID != 0)
		{
#if defined(__APPLE__)
			// Tahoe: macOS forbids non-root processes from calling
			// audit_session_port() for arbitrary asids (errno=EPERM)
			// or enumerating with auditon(A_GETPINFO_ADDR) across
			// sessions. So we MUST do the audit-session-join here,
			// while the fork-child still has root privileges, before
			// setuid drops us. Otherwise the helper post-exec runs
			// as the target user with no authority to discover or
			// join the user's gui audit session, and stays in the
			// daemon's system-side session — where com.apple.replayd
			// is unreachable, breaking screen capture.
			ILibProcessPipe_JoinUserAuditSession_OSX((uid_t)UID);
#endif
			ignore_result(setuid((uid_t)UID));
		}
		if (needSetSid != 0)
		{
			ignore_result(setsid());
		}

		if (vars != NULL)
		{
			execve(target, parameters, vars);
		}
		else
		{
			execv(target, parameters);
		}
		_exit(1);
	}
	if (set != NULL) { ILibVForkPrepareSignals_Parent_Finished(set); }
	if (spawnType != ILibProcessPipe_SpawnTypes_TERM && spawnType != ILibProcessPipe_SpawnTypes_DETACHED)
	{
		close(retVal->stdIn->mPipe_ReadEnd); retVal->stdIn->mPipe_ReadEnd = -1;
		close(retVal->stdOut->mPipe_WriteEnd); retVal->stdOut->mPipe_WriteEnd = -1;
	}
	if (spawnType != ILibProcessPipe_SpawnTypes_DETACHED)
	{
		close(retVal->stdErr->mPipe_WriteEnd); retVal->stdErr->mPipe_WriteEnd = -1;
	}
	retVal->PID = pid;
	ILibMemory_Free(vars);
#endif
	return retVal;
}
int ILibProcessPipe_Process_IsDetached(ILibProcessPipe_Process p)
{
	return(((ILibProcessPipe_Process_Object*)p)->stdErr == NULL && ((ILibProcessPipe_Process_Object*)p)->stdIn == NULL && ((ILibProcessPipe_Process_Object*)p)->stdOut == NULL);
}

#ifdef WIN32
BOOL ILibProcessPipe_Process_ReadHandler(void *chain, HANDLE event, ILibWaitHandle_ErrorStatus errors, void* user)
#else
void ILibProcessPipe_Process_ReadHandler(void* user)
#endif
{
#ifdef WIN32
	if (errors != ILibWaitHandle_ErrorStatus_NONE) { return(FALSE); }
#endif
	ILibProcessPipe_PipeObject *pipeObject = (ILibProcessPipe_PipeObject*)user;
	size_t consumed;
	int err=0;
	
#ifdef WIN32
	int firstPass = 1;
	DWORD bytesRead = 0;
	UNREFERENCED_PARAMETER(event);
#else
	int bytesRead = 0;
#endif
	pipeObject->processingLoop = 1;
	do
	{
#ifdef WIN32
		err = 0;
		if (firstPass != 0)
		{
			firstPass = 0;
			if (pipeObject->inProgress != 0)
			{
				if (GetOverlappedResult(pipeObject->mPipe_ReadEnd, pipeObject->mOverlapped, &bytesRead, FALSE) == 0 || bytesRead == 0)
				{
					pipeObject->inProgress = 0;
					err = GetLastError();
					if (err == ERROR_IO_PENDING) { return(TRUE); }
					break;
				}
				pipeObject->inProgress = 0;
			}
		}
#else
		bytesRead = (int)read(pipeObject->mPipe_ReadEnd, pipeObject->buffer + pipeObject->readOffset + pipeObject->totalRead, pipeObject->bufferSize - pipeObject->totalRead);
		if (bytesRead <= 0)
		{
			break;
		}

#endif
		pipeObject->totalRead += bytesRead;
		ILibRemoteLogging_printf(ILibChainGetLogger(pipeObject->manager->ChainLink.ParentChain), ILibRemoteLogging_Modules_Microstack_Pipe, ILibRemoteLogging_Flags_VerbosityLevel_5, "ILibProcessPipe[ReadHandler]: %u bytes read on Pipe: %p", bytesRead, (void*)pipeObject);

		if (pipeObject->handler == NULL)
		{
			//
			// Since the user doesn't care about the data, we'll just empty the buffer
			//
			pipeObject->readOffset = 0;
			pipeObject->totalRead = 0;
			continue;
		}

		while (pipeObject->PAUSED == 0)
		{
			consumed = 0;
			ILibRemoteLogging_printf(ILibChainGetLogger(pipeObject->manager->ChainLink.ParentChain), ILibRemoteLogging_Modules_Microstack_Generic, ILibRemoteLogging_Flags_VerbosityLevel_5, "ProcessPipe: buffer/%p offset/%d totalRead/%d", (void*)pipeObject->buffer, pipeObject->readOffset, pipeObject->totalRead);
			((ILibProcessPipe_GenericReadHandler)pipeObject->handler)(pipeObject->buffer + pipeObject->readOffset, pipeObject->totalRead, &consumed, pipeObject->user1, pipeObject->user2);
			if (consumed == 0)
			{
				//
				// None of the buffer was consumed
				//
				ILibRemoteLogging_printf(ILibChainGetLogger(pipeObject->manager->ChainLink.ParentChain), ILibRemoteLogging_Modules_Microstack_Pipe, ILibRemoteLogging_Flags_VerbosityLevel_5, "ILibProcessPipe[ReadHandler]: No bytes consumed on Pipe: %p", (void*)pipeObject);

				//
				// We need to move the memory to the start of the buffer, or else we risk running past the end, if we keep reading like this
				//
				memmove_s(pipeObject->buffer, pipeObject->bufferSize, pipeObject->buffer + pipeObject->readOffset, pipeObject->totalRead);
				pipeObject->readOffset = 0;

				break; // Break out of inner while loop
			}
			else if (consumed == pipeObject->totalRead)
			{
				//
				// Entire Buffer was consumed
				//
				pipeObject->readOffset = 0;
				pipeObject->totalRead = 0;

				ILibRemoteLogging_printf(ILibChainGetLogger(pipeObject->manager->ChainLink.ParentChain), ILibRemoteLogging_Modules_Microstack_Pipe, ILibRemoteLogging_Flags_VerbosityLevel_5, "ILibProcessPipe[ReadHandler]: ReadBuffer drained on Pipe: %p", (void*)pipeObject);
				break; // Break out of inner while loop
			}
			else
			{
				//
				// Only part of the buffer was consumed
				//
				pipeObject->readOffset += consumed;
				pipeObject->totalRead -= consumed;
			}
		}

		if (pipeObject->bufferSize - pipeObject->totalRead == 0)
		{
			pipeObject->buffer = (char*)realloc(pipeObject->buffer, pipeObject->bufferSize * 2);
			if (pipeObject->buffer == NULL) { ILIBCRITICALEXIT(254); }
			pipeObject->bufferSize = pipeObject->bufferSize * 2;
		}
#ifdef WIN32
		if (pipeObject->PAUSED == 0)
		{
			pipeObject->inProgress = 1;
			if (ReadFile(pipeObject->mPipe_ReadEnd, pipeObject->buffer + pipeObject->readOffset + pipeObject->totalRead, (DWORD)(pipeObject->bufferSize - pipeObject->totalRead), &bytesRead, pipeObject->mOverlapped) != TRUE)
			{
				if (GetLastError() == ERROR_IO_PENDING) { return(TRUE); }
				ILibOverlapped_NotStarted(pipeObject->mOverlapped, GetLastError());
				break;
			}
		}
#endif
	}
#ifdef WIN32
	while (pipeObject->PAUSED == 0); // Note: This is actually the end of a do-while loop
	if(bytesRead == 0 || (err != ERROR_IO_PENDING && err != 0 && pipeObject->PAUSED == 0))
#else
	while(pipeObject->PAUSED == 0); // Note: This is actually the end of a do-while loop
	err = 0;
	if (bytesRead == 0 || ((err = errno) != EAGAIN && errno != EWOULDBLOCK && pipeObject->PAUSED == 0))
#endif
	{
		//printf("Broken Pipe(%p)? (err: %d, PAUSED: %d, totalRead: %d\n", pipeObject->mPipe_ReadEnd, err, pipeObject->PAUSED, pipeObject->totalRead);
		//
		// Broken Pipe
		//
		ILibRemoteLogging_printf(ILibChainGetLogger(pipeObject->manager->ChainLink.ParentChain), ILibRemoteLogging_Modules_Microstack_Pipe, ILibRemoteLogging_Flags_VerbosityLevel_1, "ILibProcessPipe[ReadHandler]: BrokenPipe(%d) on Pipe: %p", err, (void*)pipeObject);
#ifndef WIN32
		void *pipenode = ILibLinkedList_GetNode_Search(pipeObject->manager->ActivePipes, NULL, pipeObject);
		if (pipenode != NULL)
		{
			// Flag this node for removal
			((int*)ILibLinkedList_GetExtendedMemory(pipenode))[0] = 1;
		}
#endif
		if (pipeObject->brokenPipeHandler != NULL) 
		{
			((ILibProcessPipe_GenericBrokenPipeHandler)pipeObject->brokenPipeHandler)(pipeObject); 
		}
#ifdef WIN32
		return(FALSE);
#else
		return;
#endif
	}
	else
	{
		ILibRemoteLogging_printf(ILibChainGetLogger(pipeObject->manager->ChainLink.ParentChain), ILibRemoteLogging_Modules_Microstack_Pipe, ILibRemoteLogging_Flags_VerbosityLevel_5, "ILibProcessPipe[ReadHandler]: Pipe: %p [EMPTY]", (void*)pipeObject);
	}
	pipeObject->processingLoop = 0;
	ILibRemoteLogging_printf(ILibChainGetLogger(pipeObject->manager->ChainLink.ParentChain), ILibRemoteLogging_Modules_Microstack_Generic, ILibRemoteLogging_Flags_VerbosityLevel_1, "ILibProcessPipe[ReadHandler]: Pipe: %p [EMPTY]", (void*)pipeObject);

#ifdef WIN32
	return(TRUE);
#else
	return;
#endif
}
#ifdef WIN32
static ILibTransport_DoneState ILibProcessPipe_DrainWrites(ILibProcessPipe_PipeObject *pipeObject)
{
	ILibProcessPipe_WriteData *data;
	DWORD written, length;
	while ((data = (ILibProcessPipe_WriteData*)ILibQueue_PeekQueue(pipeObject->WriteBuffer)) != NULL)
	{
		if (data->offset == data->bufferLen)
		{
			ILibQueue_DeQueue(pipeObject->WriteBuffer);
			ILibProcessPipe_WriteData_Destroy(data);
			continue;
		}
		length = (DWORD)(data->bufferLen - data->offset);
#ifdef ILIB_PROCESSPIPE_TESTING
		{
			char chunk[16];
			if (GetEnvironmentVariableA("ILIB_PROCESSPIPE_WRITE_CHUNK", chunk, sizeof(chunk)) != 0)
			{
				DWORD limit = (DWORD)strtoul(chunk, NULL, 10);
				if (limit > 0 && limit < length) { length = limit; }
			}
		}
#endif
		ResetEvent(pipeObject->queueOverlapped->hEvent);
		if (!WriteFile(pipeObject->mPipe_WriteEnd, data->buffer + data->offset, length, &written, pipeObject->queueOverlapped))
		{
			if (GetLastError() == ERROR_IO_PENDING) { return(ILibTransport_DoneState_INCOMPLETE); }
			ILibOverlapped_NotStarted(pipeObject->queueOverlapped, GetLastError());
			return(ILibTransport_DoneState_ERROR);
		}
		if (written == 0 || written > length) { return(ILibTransport_DoneState_ERROR); }
		data->offset += (int)written;
	}
	return(ILibTransport_DoneState_COMPLETE);
}
BOOL ILibProcessPipe_Process_WindowsWriteHandler(void *chain, HANDLE event, ILibWaitHandle_ErrorStatus errors, void* user)
{
	ILibProcessPipe_PipeObject *pipeObject = (ILibProcessPipe_PipeObject*)user;
	ILibProcessPipe_WriteData *data;
	ILibTransport_DoneState result = ILibTransport_DoneState_ERROR;
	DWORD written;
	ILibQueue_Lock(pipeObject->WriteBuffer);
	data = (ILibProcessPipe_WriteData*)ILibQueue_PeekQueue(pipeObject->WriteBuffer);
	if (errors == ILibWaitHandle_ErrorStatus_NONE && data != NULL &&
		GetOverlappedResult(pipeObject->mPipe_WriteEnd, pipeObject->queueOverlapped, &written, FALSE) &&
		written > 0 && written <= (DWORD)(data->bufferLen - data->offset))
	{
		data->offset += (int)written;
		result = ILibProcessPipe_DrainWrites(pipeObject);
	}
	ILibQueue_UnLock(pipeObject->WriteBuffer);
	if (result == ILibTransport_DoneState_INCOMPLETE) { return(TRUE); }
	ILibChain_RemoveWaitHandle(chain, event);
	if (result == ILibTransport_DoneState_ERROR)
	{
		// Broken Pipe
		if (pipeObject->brokenPipeHandler != NULL) { pipeObject->brokenPipeHandler(pipeObject); }
		ILibProcessPipe_FreePipe(pipeObject);
	}
	else if (pipeObject->handler != NULL)
	{
		((ILibProcessPipe_GenericSendOKHandler)pipeObject->handler)(pipeObject->user1, pipeObject->user2);
	}
	return(FALSE);
}
#endif
void ILibProcessPipe_Process_SetWriteHandler(ILibProcessPipe_PipeObject *pipeObject, ILibProcessPipe_GenericSendOKHandler handler, void* user1, void* user2)
{
	pipeObject->handler = (void*)handler;
	pipeObject->user1 = user1;
	pipeObject->user2 = user2;
}

void ILibProcessPipe_Process_StartPipeReaderWriterEx(void *object)
{
	ILibProcessPipe_PipeObject* pipeObject = (ILibProcessPipe_PipeObject*)object;
	ILibLinkedList_AddTail(pipeObject->manager->ActivePipes, pipeObject);
}

void ILibProcessPipe_Pipe_Pause(ILibProcessPipe_Pipe pipeObject)
{
	ILibProcessPipe_PipeObject *p = (ILibProcessPipe_PipeObject*)pipeObject;
	p->PAUSED = 1;

#ifdef WIN32
	if (p->mOverlapped == NULL)
	{
		// Overlapped isn't supported, so using a separate reader thread
		ResetEvent(p->mPipe_Reader_ResumeEvent);
	}
	else
	{
		ILibRemoteLogging_printf(ILibChainGetLogger(p->manager->ChainLink.ParentChain), ILibRemoteLogging_Modules_Microstack_Generic, ILibRemoteLogging_Flags_VerbosityLevel_1, "ProcessPipe.Pause(): Opaque = %p",(void*)p->mOverlapped_opaqueData);
		//ILibChain_RemoveWaitHandle(p->manager->ChainLink.ParentChain, p->mOverlapped->hEvent);
	}
#else
	ILibLinkedList_Remove(ILibLinkedList_GetNode_Search(p->manager->ActivePipes, NULL, pipeObject));
#endif
}


void ILibProcessPipe_Pipe_ResumeEx_ContinueProcessing(ILibProcessPipe_PipeObject *p)
{
	size_t consumed;
	p->PAUSED = 0;
	p->processingLoop = 1;
	while (p->PAUSED == 0 && p->totalRead > 0)
	{
		consumed = 0;
		((ILibProcessPipe_GenericReadHandler)p->handler)(p->buffer + p->readOffset, p->totalRead, &consumed, p->user1, p->user2);
		if (consumed == 0)
		{
			//
			// None of the buffer was consumed
			//
			ILibRemoteLogging_printf(ILibChainGetLogger(p->manager->ChainLink.ParentChain), ILibRemoteLogging_Modules_Microstack_Pipe, ILibRemoteLogging_Flags_VerbosityLevel_5, "ILibProcessPipe[ReadHandler]: No bytes consumed on Pipe: %p", (void*)p);

			//
			// We need to move the memory to the start of the buffer, or else we risk running past the end, if we keep reading like this
			//
			memmove_s(p->buffer, p->bufferSize, p->buffer + p->readOffset, p->totalRead);
			p->readOffset = 0;
			break;
		}
		else if (consumed == p->totalRead)
		{
			//
			// Entire Buffer was consumed
			//
			p->readOffset = 0;
			p->totalRead = 0;

			ILibRemoteLogging_printf(ILibChainGetLogger(p->manager->ChainLink.ParentChain), ILibRemoteLogging_Modules_Microstack_Pipe, ILibRemoteLogging_Flags_VerbosityLevel_5, "ILibProcessPipe[ReadHandler]: ReadBuffer drained on Pipe: %p", (void*)p);
			break; // Break out of inner while loop
		}
		else
		{
			//
			// Only part of the buffer was consumed
			//
			p->readOffset += consumed;
			p->totalRead -= consumed;
		}
	}
	p->processingLoop = 0;
}

void ILibProcessPipe_Pipe_ResumeEx(ILibProcessPipe_PipeObject* p)
{
	if (!ILibMemory_CanaryOK(p)) { return; }
	ILibRemoteLogging_printf(ILibChainGetLogger(p->manager->ChainLink.ParentChain), ILibRemoteLogging_Modules_Microstack_Generic, ILibRemoteLogging_Flags_VerbosityLevel_1, "ProcessPipe.ResumeEx(): processingLoop = %d", p->processingLoop);

#ifdef WIN32
	ILibChain_AddWaitHandle(p->manager->ChainLink.ParentChain, p->mOverlapped->hEvent, -1, ILibProcessPipe_Process_ReadHandler, p);
	p->PAUSED = 0;
#else
	ILibProcessPipe_Pipe_ResumeEx_ContinueProcessing(p);
	if (p->PAUSED == 0)
	{
		ILibLifeTime_Add(ILibGetBaseTimer(p->manager->ChainLink.ParentChain), p, 0, &ILibProcessPipe_Process_StartPipeReaderWriterEx, NULL); // Need to context switch to Chain Thread
	}
#endif
}

#ifdef WIN32
BOOL ILibProcessPipe_Process_Pipe_ReadExHandler(void *chain, HANDLE h, ILibWaitHandle_ErrorStatus status, char *buffer, DWORD bytesRead, void* user);
#endif
void ILibProcessPipe_Pipe_Resume(ILibProcessPipe_Pipe pipeObject)
{
	ILibProcessPipe_PipeObject *p = (ILibProcessPipe_PipeObject*)pipeObject;
	if (!ILibMemory_CanaryOK(p)) { return; }
#ifdef WIN32
	if (p->mOverlapped == NULL)
	{
		SetEvent(p->mPipe_Reader_ResumeEvent);
	}
	else
	{
		//ILibProcessPipe_Pipe_ResumeEx(p);
		p->PAUSED = 0;
		ILibProcessPipe_Process_Pipe_ReadExHandler(p->manager->ChainLink.ParentChain, p->mPipe_ReadEnd, ILibWaitHandle_ErrorStatus_NONE, NULL, 0, pipeObject);
		if (p->mProcess != NULL && p->mProcess->hProcess_needAdd != 0 && p->mProcess->disabled == 0)
		{
			p->mProcess->hProcess_needAdd = 0;
			ILibChain_AddWaitHandle(p->manager->ChainLink.ParentChain, p->mProcess->hProcess, -1, ILibProcessPipe_Process_OnExit, p->mProcess);
		}
	}
#else
	ILibProcessPipe_Pipe_ResumeEx(p);
#endif
}

#ifdef WIN32
DWORD ILibProcessPipe_Pipe_BackgroundReader(void *arg)
{
	ILibProcessPipe_PipeObject *pipeObject = (ILibProcessPipe_PipeObject*)arg;
	DWORD bytesRead = 0;
	size_t consumed = 0;

	while (pipeObject->PAUSED == 0 || WaitForSingleObject(pipeObject->mPipe_Reader_ResumeEvent, INFINITE) == WAIT_OBJECT_0)
	{
		// Pipe is in ACTIVE state
		pipeObject->PAUSED = 0;

		while(consumed != 0 && pipeObject->PAUSED == 0 && (pipeObject->totalRead - pipeObject->readOffset)>0)
		{
			((ILibProcessPipe_GenericReadHandler)pipeObject->handler)(pipeObject->buffer + pipeObject->readOffset, pipeObject->totalRead - pipeObject->readOffset, &consumed, pipeObject->user1, pipeObject->user2);
			if (consumed == 0)
			{
				memmove_s(pipeObject->buffer, pipeObject->bufferSize, pipeObject->buffer + pipeObject->readOffset, pipeObject->totalRead - pipeObject->readOffset);
				pipeObject->readNewOffset = pipeObject->totalRead - pipeObject->readOffset;
				pipeObject->totalRead -= pipeObject->readOffset;
				pipeObject->readOffset = 0;
			}
			else if (consumed == (pipeObject->totalRead - pipeObject->readOffset))
			{
				// Entire buffer consumed
				pipeObject->readOffset = 0;
				pipeObject->totalRead = 0;
				pipeObject->readNewOffset = 0;
				consumed = 0;
			}
			else
			{
				// Partial Consumed
				pipeObject->readOffset += consumed;
			}
		}

		if (pipeObject->PAUSED == 1) { continue; }
		if (!ReadFile(pipeObject->mPipe_ReadEnd, pipeObject->buffer + pipeObject->readOffset + pipeObject->readNewOffset, (DWORD)(pipeObject->bufferSize - pipeObject->readOffset - pipeObject->readNewOffset), &bytesRead, NULL)) { break; }

		consumed = 0;
		pipeObject->totalRead += bytesRead;
		((ILibProcessPipe_GenericReadHandler)pipeObject->handler)(pipeObject->buffer + pipeObject->readOffset, pipeObject->totalRead - pipeObject->readOffset, &consumed, pipeObject->user1, pipeObject->user2);
		pipeObject->readOffset += consumed;
		if (consumed == 0) 
		{ 
			pipeObject->readNewOffset = pipeObject->totalRead - pipeObject->readOffset;
		}
	}

	if (pipeObject->brokenPipeHandler != NULL) { pipeObject->brokenPipeHandler(pipeObject); }
	ILibProcessPipe_FreePipe(pipeObject);

	return 0;
}
#endif
#ifdef WIN32
BOOL ILibProcessPipe_Process_Pipe_ReadExHandler(void *chain, HANDLE h, ILibWaitHandle_ErrorStatus status, char *buffer, DWORD bytesRead, void* user)
{
	ILibProcessPipe_PipeObject *pipeObject = (ILibProcessPipe_PipeObject*)user;
	ILibProcessPipe_GenericReadHandler handler = (ILibProcessPipe_GenericReadHandler)pipeObject->handler;
	size_t consumed = 0;
	if (pipeObject->closing) { return(FALSE); }
	if (status == ILibWaitHandle_ErrorStatus_NONE)
	{
		ILIBLOGMESSAGEX2(LOGEX_PROCESSPIPE, "ReadExHandler[%p](%p) -> TotalRead: %llu, bytesRead: %llu", h, buffer, pipeObject->totalRead, bytesRead);
		pipeObject->totalRead += bytesRead;
		do
		{
			if (pipeObject->PAUSED == 0)
			{
				ILIBLOGMESSAGEX2(LOGEX_PROCESSPIPE, " ReadExHandler(%p, %llu, %llu); [%llu]", pipeObject->buffer + pipeObject->readOffset, pipeObject->totalRead, consumed, pipeObject->readOffset);
				pipeObject->readDispatch = 1;
				handler(pipeObject->buffer + pipeObject->readOffset, pipeObject->totalRead, &consumed, pipeObject->user1, pipeObject->user2);
				pipeObject->readDispatch = 0;
				if (pipeObject->freeAfterRead) { ILibProcessPipe_FreePipe(pipeObject); return(FALSE); }
				if (pipeObject->closing) { return(FALSE); }
				pipeObject->readOffset += consumed;
				pipeObject->totalRead -= consumed;
				ILIBLOGMESSAGEX2(LOGEX_PROCESSPIPE, "  -> readOffset: %llu, totalRead: %llu, consumed: %llu, PAUSE: %d", pipeObject->readOffset, pipeObject->totalRead, consumed, pipeObject->PAUSED);
			}
		} while (pipeObject->PAUSED == 0 && consumed != 0 && pipeObject->totalRead > 0);

		if (pipeObject->totalRead == 0) { pipeObject->readOffset = 0; }
		if (pipeObject->PAUSED == 0)
		{
			if (pipeObject->readOffset > 0)
			{
				memmove_s(pipeObject->buffer, pipeObject->bufferSize, pipeObject->buffer + pipeObject->readOffset, pipeObject->totalRead);
				pipeObject->readOffset = 0;
			}
			else if (pipeObject->totalRead == pipeObject->bufferSize)
			{
				ILibMemory_ReallocateRaw(&(pipeObject->buffer), pipeObject->bufferSize * 2);
				pipeObject->bufferSize = pipeObject->bufferSize * 2;
			}
			ILIBLOGMESSAGEX2(LOGEX_PROCESSPIPE, "ILibChain_ReadEx2() => (%p, %llu, %llu)", pipeObject->buffer, pipeObject->readOffset + pipeObject->totalRead, pipeObject->bufferSize - pipeObject->totalRead);
			ILibChain_ReadEx2(chain, h, pipeObject->mOverlapped, pipeObject->buffer + pipeObject->readOffset + pipeObject->totalRead, (DWORD)(pipeObject->bufferSize - pipeObject->totalRead), ILibProcessPipe_Process_Pipe_ReadExHandler, pipeObject, pipeObject->metadata);
			return(TRUE);
		}
		else
		{
			ILIBLOGMESSAGEX2(LOGEX_PROCESSPIPE, "HANDLE will get removed");
			return(FALSE);
		}
	}
	else
	{
		// I/O Errors
		return(FALSE);
	}
}
#endif
void ILibProcessPipe_Pipe_ResetMetadata(ILibProcessPipe_Pipe p, char *metadata)
{
	ILibProcessPipe_PipeObject *pipeObject = (ILibProcessPipe_PipeObject*)p;
	ILibMemory_Free(pipeObject->metadata);
	pipeObject->metadata = (char*)ILibMemory_SmartAllocate(strnlen_s(metadata, 1024) + 1);
	memcpy_s(pipeObject->metadata, ILibMemory_Size(pipeObject->metadata), metadata, ILibMemory_Size(pipeObject->metadata) - 1);

#ifdef WIN32
	ILibChain_WaitHandle_UpdateMetadata(pipeObject->mProcess->chain, pipeObject->mOverlapped->hEvent, pipeObject->metadata);
#endif
}
void ILibProcessPipe_Process_ResetMetadata(ILibProcessPipe_Process p, char *metadata)
{
	char tmp[1024];
	ILibProcessPipe_Process_Object *j = (ILibProcessPipe_Process_Object*)p;
	if (j == NULL || !ILibMemory_CanaryOK(j)) { return; }

	sprintf_s(tmp, sizeof(tmp), "(stdout) %s", metadata);
	ILibProcessPipe_Pipe_ResetMetadata(j->stdOut, tmp);

	sprintf_s(tmp, sizeof(tmp), "(stderr) %s", metadata);
	ILibProcessPipe_Pipe_ResetMetadata(j->stdErr, tmp);

	ILibMemory_Free(j->metadata);
	j->metadata = (char*)ILibMemory_SmartAllocate(8 + strnlen_s(metadata, 1024));
	sprintf_s(j->metadata, ILibMemory_Size(j->metadata), "%s [EXIT]", metadata);

#ifdef WIN32
	ILibChain_WaitHandle_UpdateMetadata(j->chain, j->hProcess, j->metadata);
#endif
}
char *ILibProcessPipe_Process_GetMetadata(ILibProcessPipe_Process p)
{
	return(((ILibProcessPipe_Process_Object*)p)->metadata);
}
void ILibProcessPipe_Process_StartPipeReaderEx(ILibProcessPipe_PipeObject *pipeObject, int bufferSize, ILibProcessPipe_GenericReadHandler handler, void* user1, void* user2, char *metadata)
{
	if ((pipeObject->buffer = (char*)malloc(bufferSize)) == NULL) { ILIBCRITICALEXIT(254); }
	pipeObject->bufferSize = bufferSize;
	pipeObject->handler = (void*)handler;
	pipeObject->user1 = user1;
	pipeObject->user2 = user2;
	if (metadata != NULL) { pipeObject->metadata = metadata; }

#ifdef WIN32
	if (pipeObject->mOverlapped != NULL)
	{
		// This PIPE supports Overlapped I/O
		ILibChain_ReadEx2(pipeObject->manager->ChainLink.ParentChain, pipeObject->mPipe_ReadEnd, pipeObject->mOverlapped, pipeObject->buffer, (DWORD)pipeObject->bufferSize, ILibProcessPipe_Process_Pipe_ReadExHandler, pipeObject, pipeObject->metadata);
	}
	else
	{
		// This PIPE does NOT support overlapped I/O, so we have to fake it with a background thread
		pipeObject->mPipe_Reader_ResumeEvent = CreateEvent(NULL, TRUE, TRUE, NULL);
		ILibSpawnNormalThread(&ILibProcessPipe_Pipe_BackgroundReader, pipeObject);
	}
#else
	ILibLifeTime_Add(ILibGetBaseTimer(pipeObject->manager->ChainLink.ParentChain), pipeObject, 0, &ILibProcessPipe_Process_StartPipeReaderWriterEx, NULL); // Need to context switch to Chain Thread
#endif
}
void ILibProcessPipe_Process_PipeHandler_StdOut(char *buffer, size_t bufferLen, size_t* bytesConsumed, void* user1, void *user2)
{
	ILibProcessPipe_Process_Object *j = (ILibProcessPipe_Process_Object*)user1;
	if (user2 != NULL)
	{
		((ILibProcessPipe_Process_OutputHandler)user2)(j, buffer, bufferLen, bytesConsumed, j->userObject);
	}
}
void ILibProcessPipe_Process_PipeHandler_StdIn(void *user1, void *user2)
{
	ILibProcessPipe_Process_Object* j = (ILibProcessPipe_Process_Object*)user1;
	ILibProcessPipe_Process_SendOKHandler sendOk = (ILibProcessPipe_Process_SendOKHandler)user2;

	if (sendOk != NULL) sendOk(j, j->userObject);
}

#ifdef WIN32
void ILibProcessPipe_Process_OnExit_ChainSink(void *chain, void *user)
{
	ILibProcessPipe_Process_Object* j = (ILibProcessPipe_Process_Object*)user;
	DWORD exitCode;
	BOOL result;
	if (j->disabled != 0) { return; }

	result = GetExitCodeProcess(j->hProcess, &exitCode);
	j->exiting = 1;
	j->exitHandler(j, exitCode, j->userObject);
	j->exiting ^= 1;
	
	if (j->exiting == 0) { ILibProcessPipe_Process_Destroy(j); }
}
#ifdef WIN32
void __stdcall ILibProcessPipe_Process_OnExit_ChainSink_APC(ULONG_PTR obj)
{
	ILibProcessPipe_Process_OnExit_ChainSink(NULL, (void*)obj);
}
#endif
BOOL ILibProcessPipe_Process_OnExit(void *chain, HANDLE event, ILibWaitHandle_ErrorStatus errors, void* user)
{
	ILibProcessPipe_Process_Object* j = (ILibProcessPipe_Process_Object*)user;
	if (errors != ILibWaitHandle_ErrorStatus_NONE) { return(FALSE); }

	UNREFERENCED_PARAMETER(event);
	ILibChain_RemoveWaitHandle(j->chain, j->hProcess);

	if ((j->stdOut != NULL && j->stdOut->PAUSED != 0 && j->stdOut->totalRead > 0) || (j->stdErr != NULL && j->stdErr->PAUSED != 0 && j->stdErr->totalRead > 0))
	{
		j->hProcess_needAdd = 1;
		return(TRUE);
	}
	else
	{
		if (j->exitHandler != NULL)
		{
			ILibProcessPipe_Process_OnExit_ChainSink(j->chain, user);
		}
		else
		{
			ILibProcessPipe_Process_Destroy(j);
		}
		return(FALSE);
	}
}
#endif
void ILibProcessPipe_Process_UpdateUserObject(ILibProcessPipe_Process module, void *userObj)
{
	if (ILibMemory_CanaryOK(module)) { ((ILibProcessPipe_Process_Object*)module)->userObject = userObj; }
}
#ifdef WIN32
void ILibProcessPipe_Process_RemoveHandlers(ILibProcessPipe_Process module)
{
	ILibProcessPipe_Process_Object* j = (ILibProcessPipe_Process_Object*)module;
	if (j != NULL && ILibMemory_CanaryOK(j))
	{
		j->disabled = 1;
		ILibChain_RemoveWaitHandle(j->chain, j->hProcess);
	}
}
#endif
void ILibProcessPipe_Process_AddHandlers(ILibProcessPipe_Process module, int bufferSize, ILibProcessPipe_Process_ExitHandler exitHandler, ILibProcessPipe_Process_OutputHandler stdOut, ILibProcessPipe_Process_OutputHandler stdErr, ILibProcessPipe_Process_SendOKHandler sendOk, void *user)
{
	ILibProcessPipe_Process_Object* j = (ILibProcessPipe_Process_Object*)module;
	if (j != NULL && ILibMemory_CanaryOK(j))
	{
		j->userObject = user;
		j->exitHandler = exitHandler;

		if (j->stdOut == NULL || j->stdErr == NULL || j->stdIn == NULL)
		{
#ifdef WIN32
			ILibChain_AddWaitHandleEx(j->parent->ChainLink.ParentChain, j->hProcess, -1, ILibProcessPipe_Process_OnExit, j, j->metadata);
#endif
			return;
		}
		if (j->stdOut->metadata == NULL) { j->stdOut->metadata = ILibMemory_SmartAllocate_FromString("process_handle_stdout"); }
		if (j->stdErr->metadata == NULL) { j->stdErr->metadata = ILibMemory_SmartAllocate_FromString("process_handle_stderr"); }
		if (j->metadata == NULL) { j->metadata = ILibMemory_SmartAllocate_FromString("process_handle_exit"); }

		ILibProcessPipe_Process_StartPipeReaderEx(j->stdOut, bufferSize, &ILibProcessPipe_Process_PipeHandler_StdOut, j, stdOut, NULL);
		ILibProcessPipe_Process_StartPipeReaderEx(j->stdErr, bufferSize, &ILibProcessPipe_Process_PipeHandler_StdOut, j, stdErr, NULL);
		ILibProcessPipe_Process_SetWriteHandler(j->stdIn, &ILibProcessPipe_Process_PipeHandler_StdIn, j, sendOk);
#ifdef WIN32
		ILibChain_AddWaitHandleEx(j->parent->ChainLink.ParentChain, j->hProcess, -1, ILibProcessPipe_Process_OnExit, j, j->metadata);
#endif
	}
}
#ifdef WIN32
void ILibProcessPipe_Process_GetWaitHandles(ILibProcessPipe_Process p, HANDLE *hProcess, HANDLE *read, HANDLE *write, HANDLE *error)
{
	ILibProcessPipe_Process_Object* j = (ILibProcessPipe_Process_Object*)p;
	*hProcess = j->hProcess;
	*read = j->stdOut->mOverlapped->hEvent;
	*error = j->stdErr->mOverlapped->hEvent;
	*write = j->stdIn->queueOverlapped->hEvent;
}
#endif
void ILibProcessPipe_Pipe_Close(ILibProcessPipe_Pipe po)
{
	ILibProcessPipe_PipeObject* pipeObject = (ILibProcessPipe_PipeObject*)po;
	if (pipeObject != NULL)
	{
#ifdef WIN32
		pipeObject->closing = 1;
		ILibProcessPipe_CancelOperation(pipeObject, pipeObject->mPipe_WriteEnd, pipeObject->queueOverlapped);
		ILibProcessPipe_CancelOperation(pipeObject, pipeObject->mPipe_WriteEnd, pipeObject->mwOverlapped);
		if (pipeObject->mPipe_WriteEnd == pipeObject->mPipe_ReadEnd)
		{
			ILibProcessPipe_CancelOperation(pipeObject, pipeObject->mPipe_ReadEnd, pipeObject->mOverlapped);
			pipeObject->mPipe_ReadEnd = NULL;
		}
		CloseHandle(pipeObject->mPipe_WriteEnd);
		pipeObject->mPipe_WriteEnd = NULL;
#else
		close(pipeObject->mPipe_WriteEnd);
		pipeObject->mPipe_WriteEnd = -1;
#endif
	}
}

ILibTransport_DoneState ILibProcessPipe_Pipe_Write(ILibProcessPipe_Pipe po, char* buffer, int bufferLen, ILibTransport_MemoryOwnership ownership)
{
	ILibProcessPipe_PipeObject* pipeObject = (ILibProcessPipe_PipeObject*)po;
	ILibTransport_DoneState retVal = ILibTransport_DoneState_ERROR;

	if (pipeObject == NULL)
	{
		return(ILibTransport_DoneState_ERROR);
	}

	if (pipeObject->WriteBuffer == NULL)
	{
		pipeObject->WriteBuffer = ILibQueue_Create();
	}

#ifdef WIN32
	int startWrite;
	if (pipeObject->closing || pipeObject->mPipe_WriteEnd == NULL || bufferLen < 0)
	{
		if (ownership == ILibTransport_MemoryOwnership_CHAIN) { free(buffer); }
		return(ILibTransport_DoneState_ERROR);
	}
	if (pipeObject->queueOverlapped == NULL)
	{
		pipeObject->queueOverlapped = (OVERLAPPED*)calloc(1, sizeof(OVERLAPPED));
		if (pipeObject->queueOverlapped != NULL) { pipeObject->queueOverlapped->hEvent = CreateEvent(NULL, TRUE, FALSE, NULL); }
		if (pipeObject->queueOverlapped == NULL || pipeObject->queueOverlapped->hEvent == NULL)
		{
			if (ownership == ILibTransport_MemoryOwnership_CHAIN) { free(buffer); }
			free(pipeObject->queueOverlapped);
			pipeObject->queueOverlapped = NULL;
			return(ILibTransport_DoneState_ERROR);
		}
	}
	ILibQueue_Lock(pipeObject->WriteBuffer);
	startWrite = ILibQueue_IsEmpty(pipeObject->WriteBuffer);
	retVal = startWrite ? ILibTransport_DoneState_COMPLETE : ILibTransport_DoneState_INCOMPLETE;
	ILibQueue_EnQueue(pipeObject->WriteBuffer, ILibProcessPipe_WriteData_Create(buffer, bufferLen, ownership));
	if (retVal == ILibTransport_DoneState_COMPLETE) { retVal = ILibProcessPipe_DrainWrites(pipeObject); }
	ILibQueue_UnLock(pipeObject->WriteBuffer);
	if (startWrite && retVal == ILibTransport_DoneState_INCOMPLETE)
	{
		ILibChain_AddWaitHandle(pipeObject->manager->ChainLink.ParentChain, pipeObject->queueOverlapped->hEvent, -1, ILibProcessPipe_Process_WindowsWriteHandler, pipeObject);
	}
	else if (retVal == ILibTransport_DoneState_ERROR)
	{
		if (pipeObject->brokenPipeHandler != NULL) { pipeObject->brokenPipeHandler(pipeObject); }
		ILibProcessPipe_FreePipe(pipeObject);
	}
	return(retVal);
#else
	ILibQueue_Lock(pipeObject->WriteBuffer);
	if (ILibQueue_IsEmpty(pipeObject->WriteBuffer) == 0)
	{
		ILibQueue_EnQueue(pipeObject->WriteBuffer, ILibProcessPipe_WriteData_Create(buffer, bufferLen, ownership));
	}
	else
	{
		int result = (int)write(pipeObject->mPipe_WriteEnd, buffer, bufferLen);
		while (result >= 0 && result < bufferLen)
		{
			buffer += result;
			bufferLen -= result;
			result = (int)write(pipeObject->mPipe_WriteEnd, buffer, bufferLen);
		}
		if (result == bufferLen) { retVal = ILibTransport_DoneState_COMPLETE; }
		else
		{
			if (result < 0 && (errno == EAGAIN || errno == EWOULDBLOCK))
			{
				retVal = ILibTransport_DoneState_INCOMPLETE;
				ILibQueue_EnQueue(pipeObject->WriteBuffer, ILibProcessPipe_WriteData_Create(buffer, bufferLen, ownership));
				ILibLifeTime_Add(ILibGetBaseTimer(pipeObject->manager->ChainLink.ParentChain), pipeObject, 0, &ILibProcessPipe_Process_StartPipeReaderWriterEx, NULL); // Need to context switch to Chain Thread
			}
			else
			{
				if (pipeObject->manager != NULL)
				{
					ILibRemoteLogging_printf(ILibChainGetLogger(pipeObject->manager->ChainLink.ParentChain), ILibRemoteLogging_Modules_Microstack_Pipe, ILibRemoteLogging_Flags_VerbosityLevel_1, "ILibProcessPipe[Write]: BrokenPipe(%d) on Pipe: %p", result < 0 ? errno : 0, (void*)pipeObject);
				}
				ILibQueue_UnLock(pipeObject->WriteBuffer);
				if (pipeObject->brokenPipeHandler != NULL)
				{
					((ILibProcessPipe_GenericBrokenPipeHandler)pipeObject->brokenPipeHandler)(pipeObject);
				}
				ILibProcessPipe_FreePipe(pipeObject);
				return(ILibTransport_DoneState_ERROR);
			}
		}
	}
	ILibQueue_UnLock(pipeObject->WriteBuffer);
	
	return retVal;
#endif
}
void ILibProcessPipe_Process_CloseStdIn(ILibProcessPipe_Process p)
{
	ILibProcessPipe_Process_Object *j = (ILibProcessPipe_Process_Object*)p;
	if (ILibMemory_CanaryOK(j))
	{
		ILibProcessPipe_Pipe_Close(j->stdIn);
	}
}
ILibTransport_DoneState ILibProcessPipe_Process_WriteStdIn(ILibProcessPipe_Process p, char* buffer, int bufferLen, ILibTransport_MemoryOwnership ownership)
{
	ILibProcessPipe_Process_Object *j = (ILibProcessPipe_Process_Object*)p;
	if (ILibMemory_CanaryOK(j))
	{
		return(ILibProcessPipe_Pipe_Write(j->stdIn, buffer, bufferLen, ownership));
	}
	else
	{
		return(ILibTransport_DoneState_ERROR);
	}
}

void ILibProcessPipe_Pipe_ReadSink(char *buffer, size_t bufferLen, size_t* bytesConsumed, void* user1, void* user2)
{
	ILibProcessPipe_Pipe target = (ILibProcessPipe_Pipe)user1;

	if (user2 != NULL) { ((ILibProcessPipe_Pipe_ReadHandler)user2)(target, buffer, bufferLen, bytesConsumed); }
}
void ILibProcessPipe_Pipe_AddPipeReadHandler(ILibProcessPipe_Pipe targetPipe, int bufferSize, ILibProcessPipe_Pipe_ReadHandler OnReadHandler)
{
	ILibProcessPipe_Process_StartPipeReader(targetPipe, bufferSize, &ILibProcessPipe_Pipe_ReadSink, targetPipe, OnReadHandler);
}
#ifdef WIN32
BOOL ILibProcessPipe_Pipe_ReadEx_sink(void *chain, HANDLE h, ILibWaitHandle_ErrorStatus status, void* user)
{
	ILibProcessPipe_PipeObject *j = (ILibProcessPipe_PipeObject*)user;
	DWORD bytesRead = 0;

	if (j->closing || status == ILibWaitHandle_ErrorStatus_REMOVED || status == ILibWaitHandle_ErrorStatus_INVALID_HANDLE) { return(FALSE); }

	if (GetOverlappedResult(j->mPipe_ReadEnd, j->mOverlapped, &bytesRead, FALSE))
	{
		if (j->user2 != NULL) { ((ILibProcessPipe_Pipe_ReadExHandler)j->user2)(j, j->user1, 0, j->buffer, (int)bytesRead); }
	}
	else
	{
		if (GetLastError() == ERROR_IO_PENDING)
		{
			return(TRUE);
		}
		else
		{
			if (j->user2 != NULL) { ((ILibProcessPipe_Pipe_ReadExHandler)j->user2)(j, j->user1, 1, j->buffer, 0); }
		}
	}

	return(FALSE);
}
int ILibProcessPipe_Pipe_ReadEx(ILibProcessPipe_Pipe targetPipe, char *buffer, int bufferLength, void *user, ILibProcessPipe_Pipe_ReadExHandler OnReadHandler)
{
	ILibProcessPipe_PipeObject *j = (ILibProcessPipe_PipeObject*)targetPipe;
	DWORD bytesRead = 0;
	int ret = 0;

	if (ReadFile(j->mPipe_ReadEnd, buffer, bufferLength, &bytesRead, j->mOverlapped))
	{
		// Complete
		if (OnReadHandler != NULL) { OnReadHandler(j, user, 0, buffer, (int)bytesRead); }
	}
	else
	{
		if (GetLastError() == ERROR_IO_PENDING)
		{
			j->buffer = buffer;
			j->bufferSize = bufferLength;
			j->bufferOwner = ILibTransport_MemoryOwnership_USER;
			j->user1 = user;
			j->user2 = OnReadHandler;
			ILibChain_AddWaitHandle(j->manager->ChainLink.ParentChain, j->mOverlapped->hEvent, -1, ILibProcessPipe_Pipe_ReadEx_sink, j);
		}
		else
		{
			ILibOverlapped_NotStarted(j->mOverlapped, GetLastError());
			ret = 1;
		}
	}
	return(ret);
}
BOOL ILibProcessPipe_Pipe_WriteEx_sink(void *chain, HANDLE h, ILibWaitHandle_ErrorStatus status, void* user)
{
	ILibProcessPipe_PipeObject *j = (ILibProcessPipe_PipeObject*)user;
	DWORD bytesWritten;

	if (GetOverlappedResult(j->mPipe_WriteEnd, j->mwOverlapped, &bytesWritten, FALSE))
	{
		if (j->user4 != NULL)
		{
			((ILibProcessPipe_Pipe_WriteExHandler)j->user4)(j, j->user3, bytesWritten > 0 ? 0 : 1, (int)bytesWritten);
		}
	}
	else
	{
		if (GetLastError() == ERROR_IO_PENDING)
		{
			return(TRUE);
		}
		else
		{
			if (j->user4 != NULL)
			{
				((ILibProcessPipe_Pipe_WriteExHandler)j->user4)(j, j->user3, 1, 0);
			}
		}
	}
	return(FALSE);
}
ILibTransport_DoneState ILibProcessPipe_Pipe_WriteEx(ILibProcessPipe_Pipe targetPipe, char *buffer, int bufferLength, void *user, ILibProcessPipe_Pipe_WriteExHandler OnWriteHandler)
{
	ILibProcessPipe_PipeObject *j = (ILibProcessPipe_PipeObject*)targetPipe;
	if (j == NULL || j->closing || bufferLength < 0) { return(ILibTransport_DoneState_ERROR); }
	if (j->mwOverlapped == NULL)
	{
		j->mwOverlapped = (OVERLAPPED*)calloc(1, sizeof(OVERLAPPED));
		if (j->mwOverlapped == NULL) { return(ILibTransport_DoneState_ERROR); }
		if ((j->mwOverlapped->hEvent = CreateEvent(NULL, TRUE, FALSE, NULL)) == NULL)
		{
			free(j->mwOverlapped);
			j->mwOverlapped = NULL;
			return(ILibTransport_DoneState_ERROR);
		}
	}
	j->user3 = user;
	j->user4 = OnWriteHandler;

	if (!WriteFile(j->mPipe_WriteEnd, buffer, bufferLength, NULL, j->mwOverlapped))
	{
		if (GetLastError() == ERROR_IO_PENDING)
		{
			ILibChain_AddWaitHandle(j->manager->ChainLink.ParentChain, j->mwOverlapped->hEvent, -1, ILibProcessPipe_Pipe_WriteEx_sink, j);
			return(ILibTransport_DoneState_INCOMPLETE);
		}
		// Error
		ILibOverlapped_NotStarted(j->mwOverlapped, GetLastError());
		if (OnWriteHandler != NULL) { OnWriteHandler(j, user, 1, 0); }
		return(ILibTransport_DoneState_ERROR);
	}
	else
	{
		// Write completed
		if (OnWriteHandler != NULL) { OnWriteHandler(j, user, 0, bufferLength); }
		return(ILibTransport_DoneState_COMPLETE);
	}


//	ILibProcessPipe_PipeObject *j = (ILibProcessPipe_PipeObject*)targetPipe;
//	if (j->mwOverlapped == NULL)
//	{
//		void **extra;
//		j->mwOverlapped = (OVERLAPPED*)ILibMemory_Allocate(sizeof(OVERLAPPED), sizeof(void*), NULL, (void**)&extra);
//		extra[0] = j;
//}
//	j->user3 = user;
//	j->user4 = OnWriteHandler;
//	if (!WriteFileEx(j->mPipe_WriteEnd, buffer, bufferLength, j->mwOverlapped, ILibProcessPipe_Pipe_Write_CompletionRoutine))
//	{
//		return(GetLastError());
//	}
//	else
//	{
//		return(0);
//	}
}
DWORD ILibProcessPipe_Process_GetPID(ILibProcessPipe_Process p) { return(p != NULL ? (DWORD)((ILibProcessPipe_Process_Object*)p)->PID : 0); }
#else
pid_t ILibProcessPipe_Process_GetPID(ILibProcessPipe_Process p) { return(p != NULL ? (pid_t)((ILibProcessPipe_Process_Object*)p)->PID : 0); }
int ILibProcessPipe_Process_GetPTY(ILibProcessPipe_Process p) { return(p != NULL ? ((ILibProcessPipe_Process_Object*)p)->PTY : 0); }
#endif
