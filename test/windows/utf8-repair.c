// The server closes the agent's connection on a text frame that is not valid UTF-8, so nothing invalid may get past the repair.
#ifdef WIN32
#include <winsock2.h>
#include <windows.h>
#endif
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "microstack/ILibParsers.h"

static int failures;
static void check(const char *name, const char *in, const char *expected)
{
	size_t len = strlen(in), outLen = len;
	char *fixed = ILibUTF8_Repair(in, len, &outLen);
	const char *out = fixed == NULL ? in : fixed;
	if (outLen != strlen(expected) || memcmp(out, expected, outLen) != 0) { printf("FAIL: %s [%.*s]\n", name, (int)outLen, out); ++failures; }
	free(fixed);
}
int main(void)
{
	unsigned char noise[64];
	unsigned int seed = 1, i, j;

#ifdef WIN32
	UINT cp = GetOEMCP();
	// a-acute, e-acute and c-cedilla have the same byte in code pages 437 and 850
	if (cp == 437 || cp == 850)
	{
		check("oem", "M\xA0scara, s\x82rie, servi\x87o", "M\xC3\xA1scara, s\xC3\xA9rie, servi\xC3\xA7o");
		check("mixed", "\xC3\xA3 \xA0", "\xC3\xA3 \xC3\xA1");
	}
	if (cp == 850) { check("tilde keeps the next letter", "n\xC6o", "n\xC3\xA3o"); }
#else
	check("stray byte", "n\xE3o", "n\xEF\xBF\xBDo");
#endif
	check("valid", "a\xC3\xA3\xE2\x82\xAC\xF0\x9F\x98\x80", "a\xC3\xA3\xE2\x82\xAC\xF0\x9F\x98\x80");
	check("surrogate pair", "x\xED\xA0\xBD\xED\xB8\x80y", "x\xF0\x9F\x98\x80y");
	check("empty", "", "");

	for (i = 0; i < 1000000; ++i)
	{
		size_t len = i % sizeof(noise), outLen = 0, again = 0;
		char *fixed;
		for (j = 0; j < len; ++j) { seed = seed * 1103515245 + 12345; noise[j] = (unsigned char)((seed >> 16) & 1 ? 0xE0 | (seed >> 20) : (seed >> 20)); }
		fixed = ILibUTF8_Repair((char*)noise, len, &outLen);
#ifdef WIN32
		if (MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, fixed == NULL ? (char*)noise : fixed, (int)(fixed == NULL ? len : outLen), NULL, 0) == 0 && len > 0) { printf("FAIL: noise %u is not UTF-8\n", i); return(1); }
#endif
		if (fixed != NULL && ILibUTF8_Repair(fixed, outLen, &again) != NULL) { printf("FAIL: noise %u changes twice\n", i); return(1); }
		if (fixed != NULL && outLen > len * 3) { printf("FAIL: noise %u overflows\n", i); return(1); }
		free(fixed);
	}
	if (failures != 0) { return(1); }
	printf("UTF8_REPAIR PASS\n");
	return(0);
}
