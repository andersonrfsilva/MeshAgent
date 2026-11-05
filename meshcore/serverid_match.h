#ifndef MESHAGENT_SERVERID_MATCH_H
#define MESHAGENT_SERVERID_MATCH_H

#include <stddef.h>

// Returns 1 only if the NUL-terminated lock (at most lockCap bytes) and the length-delimited id
// have equal length and equal contents, ignoring ASCII case. Never reads id[idLen].
static int MeshAgent_ServerIdMatches(const char* lock, size_t lockCap, const char* id, size_t idLen)
{
	size_t lockLen = 0;
	size_t i;

	if (lock == NULL || id == NULL || lockCap == 0) { return 0; }
	while (lockLen < lockCap && lock[lockLen] != 0) { ++lockLen; }
	if (lockLen == lockCap || lockLen != idLen) { return 0; }
	for (i = 0; i < idLen; ++i)
	{
		unsigned char a = (unsigned char)lock[i];
		unsigned char b = (unsigned char)id[i];
		if (a >= 'A' && a <= 'Z') { a = (unsigned char)(a + ('a' - 'A')); }
		if (b >= 'A' && b <= 'Z') { b = (unsigned char)(b + ('a' - 'A')); }
		if (a != b) { return 0; }
	}
	return 1;
}

#endif
