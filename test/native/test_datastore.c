#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "ILibParsers.h"
#include "ILibSimpleDataStore.h"
#include "t.h"

TEST(test_datastore_put_get_compact_reopen)
{
	char dir[] = "/tmp/ilib-native-test-XXXXXX";
	char path[sizeof(dir) + 16];
	char tmppath[sizeof(path) + 8];
	char key[] = "k\x01" "ey";
	char v1[] = { 'o', 'n', 'e', 0, 'x' };
	char v2[] = { 't', 'w', 'o', 0, 'y', 'z' };
	char buf[64];
	ILibSimpleDataStore ds;

	if (mkdtemp(dir) == NULL) { CHECK(!"mkdtemp"); return; }
	snprintf(path, sizeof(path), "%s/test.db", dir);
	snprintf(tmppath, sizeof(tmppath), "%s.tmp", path);

	ds = ILibSimpleDataStore_Create(path);
	CHECK(ds != NULL);
	if (ds != NULL)
	{
		// PutEx and Compact return 0 on success; GetEx returns the value length, 0 when missing
		CHECK_INT(ILibSimpleDataStore_PutEx(ds, key, 4, v1, sizeof(v1)), 0);
		CHECK_INT(ILibSimpleDataStore_GetEx(ds, key, 4, buf, sizeof(buf)), sizeof(v1));
		CHECK_BYTES(buf, v1, sizeof(v1));

		CHECK_INT(ILibSimpleDataStore_PutEx(ds, key, 4, v2, sizeof(v2)), 0);
		CHECK_INT(ILibSimpleDataStore_GetEx(ds, key, 4, buf, sizeof(buf)), sizeof(v2));
		CHECK_BYTES(buf, v2, sizeof(v2));

		CHECK_INT(ILibSimpleDataStore_Compact(ds), 0);
		CHECK_INT(ILibSimpleDataStore_GetEx(ds, key, 4, buf, sizeof(buf)), sizeof(v2));
		CHECK_BYTES(buf, v2, sizeof(v2));
		ILibSimpleDataStore_Close(ds);
	}

	ds = ILibSimpleDataStore_Create(path);
	CHECK(ds != NULL);
	if (ds != NULL)
	{
		memset(buf, 0, sizeof(buf));
		CHECK_INT(ILibSimpleDataStore_GetEx(ds, key, 4, buf, sizeof(buf)), sizeof(v2));
		CHECK_BYTES(buf, v2, sizeof(v2));
		ILibSimpleDataStore_Close(ds);
	}

	unlink(path);
	unlink(tmppath);
	rmdir(dir);
}

void test_datastore(void)
{
	test_datastore_put_get_compact_reopen();
}
