#include <stdlib.h>
#include "ILibParsers.h"
#include "t.h"

static char keys[4];

static void noop_a(void *data) { (void)data; }
static void noop_b(void *data) { (void)data; }

static void timer_identity_setup(void *chain, void *user)
{
	void *lt = ILibCreateLifeTime(chain);
	(void)user;

	// Same data replaces the pending timer, even with a different callback
	ILibLifeTime_AddEx(lt, keys, 100000, noop_a, NULL);
	CHECK_INT(ILibLifeTime_Count(lt), 1);
	ILibLifeTime_AddEx(lt, keys, 100000, noop_b, NULL);
	CHECK_INT(ILibLifeTime_Count(lt), 1);

	// Distinct data coexists
	ILibLifeTime_AddEx(lt, keys + 1, 100000, noop_a, NULL);
	ILibLifeTime_AddEx(lt, keys + 2, 100000, noop_a, NULL);
	CHECK_INT(ILibLifeTime_Count(lt), 3);

	ILibLifeTime_AddEx(lt, keys, 100000, noop_a, NULL);
	CHECK_INT(ILibLifeTime_Count(lt), 3);
	CHECK(ILibLifeTime_GetExpiration(lt, keys + 1) > 0);
	CHECK(ILibLifeTime_GetExpiration(lt, keys + 2) > 0);

	ILibLifeTime_Remove(lt, keys);
	CHECK_INT(ILibLifeTime_Count(lt), 2);
	ILibLifeTime_Remove(lt, keys + 1);
	CHECK_INT(ILibLifeTime_Count(lt), 1);
	ILibLifeTime_Remove(lt, keys + 2);
	CHECK_INT(ILibLifeTime_Count(lt), 0);

	ILibStopChain(chain);
}

TEST(test_timer_identity)
{
	void *chain = ILibCreateChain();

	ILibChain_RunOnMicrostackThreadEx(chain, timer_identity_setup, NULL);
	ILibStartChain(chain);
}
