#include <stdlib.h>
#include <string.h>
#include "../../meshcore/serverid_match.h"
#include "t.h"

TEST(test_serverid)
{
	char lock[8];
	char unterminated[4] = { 'a', 'b', 'c', 'd' };
	char *exact;

	memset(lock, 0, sizeof(lock));
	memcpy(lock, "ABcd12", 6);

	CHECK_INT(MeshAgent_ServerIdMatches(lock, sizeof(lock), "ABcd12", 6), 1);
	CHECK_INT(MeshAgent_ServerIdMatches(lock, sizeof(lock), "abCD12", 6), 1);
	// Same length, one different byte
	CHECK_INT(MeshAgent_ServerIdMatches(lock, sizeof(lock), "ABcd13", 6), 0);
	// Shorter prefix and longer ID
	CHECK_INT(MeshAgent_ServerIdMatches(lock, sizeof(lock), "ABcd1", 5), 0);
	CHECK_INT(MeshAgent_ServerIdMatches(lock, sizeof(lock), "ABcd123", 7), 0);
	// ID longer than lock capacity
	CHECK_INT(MeshAgent_ServerIdMatches(lock, sizeof(lock), "ABcd12000000000", 15), 0);
	// Lock without a NUL inside its capacity
	CHECK_INT(MeshAgent_ServerIdMatches(unterminated, sizeof(unterminated), "abcd", 4), 0);
	// Zero capacity and NULL inputs
	CHECK_INT(MeshAgent_ServerIdMatches(lock, 0, "ABcd12", 6), 0);
	CHECK_INT(MeshAgent_ServerIdMatches(NULL, sizeof(lock), "ABcd12", 6), 0);
	CHECK_INT(MeshAgent_ServerIdMatches(lock, sizeof(lock), NULL, 6), 0);

	// ID buffer of exactly the supplied length: ASan flags any read of id[idLen]
	exact = (char*)malloc(6);
	if (exact == NULL) { ++failures; return; }
	memcpy(exact, "abcd12", 6);
	CHECK_INT(MeshAgent_ServerIdMatches(lock, sizeof(lock), exact, 6), 1);
	exact[5] = '3';
	CHECK_INT(MeshAgent_ServerIdMatches(lock, sizeof(lock), exact, 6), 0);
	free(exact);
}
