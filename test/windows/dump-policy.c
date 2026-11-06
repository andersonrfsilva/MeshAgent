#include "microstack/ILibParsers.h"

int wmain(int argc, wchar_t **argv)
{
	ILib_DumpEnabledContext exception = { 0 };
	volatile char syntheticData[] = "ma-033 disposable dump fixture";
	if (argc != 2) { return 2; }
	g_ILibCrashDump_path = (char*)argv[1];
	__try
	{
		RaiseException(EXCEPTION_ACCESS_VIOLATION, 0, 0, NULL);
	}
	__except (ILib_WindowsExceptionFilterEx(GetExceptionCode(), GetExceptionInformation(), &exception))
	{
		ILib_WindowsExceptionDebugEx(&exception);
	}
	return syntheticData[0] == 'm' ? 0 : 1;
}
