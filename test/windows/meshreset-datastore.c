#include "microstack/ILibSimpleDataStore.h"
#include <assert.h>
#include <stdio.h>

extern int ILibDeflate(char *, size_t, char *, size_t *, uint32_t *);
extern int ILibInflate(char *, size_t, char *, size_t *, uint32_t);
extern uint32_t crc32c(uint32_t, const unsigned char *, uint32_t);
extern uint32_t crc32(uint32_t, const unsigned char *, uint32_t);

static char plain[] = "uncompressed sentinel";
static char packed[] = "compressed sentinel compressed sentinel compressed sentinel";
static char core[] = "CoreModule payload CoreModule payload CoreModule payload";

static void check(ILibSimpleDataStore db, int present)
{
	char buffer[256];
	assert(ILibSimpleDataStore_Get(db, "plain", buffer, sizeof(buffer)) == sizeof(plain));
	assert(memcmp(buffer, plain, sizeof(plain)) == 0);
	assert(ILibSimpleDataStore_Get(db, "packed", buffer, sizeof(buffer)) == sizeof(packed));
	assert(memcmp(buffer, packed, sizeof(packed)) == 0);
	assert(ILibSimpleDataStore_Get(db, "CoreModule", buffer, sizeof(buffer)) == (present ? sizeof(core) : 0));
	if (present) { assert(memcmp(buffer, core, sizeof(core)) == 0); }
}

int main(int argc, char **argv)
{
	ILibSimpleDataStore db;
	char compressed[256], output[256];
	size_t compressedLen = sizeof(compressed), outputLen = sizeof(output);
	uint32_t crc;
	assert(argc == 4);
	assert(crc32c(0, (unsigned char*)"123456789", 9) == 0xE3069283);
	assert(ILibDeflate(core, sizeof(core), compressed, &compressedLen, &crc) == 0);
	assert(crc == crc32(0, (unsigned char*)compressed, (uint32_t)compressedLen));
	crc = crc32(0, (unsigned char*)core, sizeof(core));
	assert(ILibInflate(compressed, compressedLen, output, &outputLen, crc) == 0);
	assert(outputLen == sizeof(core) && memcmp(core, output, sizeof(core)) == 0);
	outputLen = 1;
	assert(ILibInflate(compressed, compressedLen, output, &outputLen, crc) != 0);
	db = ILibSimpleDataStore_Create(argv[2]);
	assert(db != NULL && !ILibSimpleDataStore_IsCacheOnly(db));
	if (strcmp(argv[1], "create") == 0 || strcmp(argv[1], "selftest") == 0)
	{
		assert(ILibSimpleDataStore_PutEx(db, "plain", 5, plain, sizeof(plain)) == 0);
		assert(ILibSimpleDataStore_PutCompressed(db, "packed", 6, packed, sizeof(packed)) == 0);
		if (atoi(argv[3]))
		{
			assert(ILibSimpleDataStore_PutCompressed(db, "CoreModule", 10, core, sizeof(core)) == 0);
		}
		else
		{
			assert(ILibSimpleDataStore_PutEx(db, "CoreModule", 10, core, sizeof(core)) == 0);
		}
		ILibSimpleDataStore_Close(db);
		db = ILibSimpleDataStore_Create(argv[2]);
		assert(db != NULL);
		check(db, 1);
		if (strcmp(argv[1], "selftest") == 0)
		{
			assert(ILibSimpleDataStore_Delete(db, "CoreModule") == 1);
			ILibSimpleDataStore_ConfigCompact(db, 0);
			assert(ILibSimpleDataStore_Compact(db) == 0);
			ILibSimpleDataStore_Close(db);
			db = ILibSimpleDataStore_Create(argv[2]);
			assert(db != NULL);
			check(db, 0);
		}
	}
	else
	{
		assert(strcmp(argv[1], "check") == 0);
		check(db, atoi(argv[3]));
	}
	ILibSimpleDataStore_Close(db);
	puts("DATASTORE_CHECK_PASS");
	return 0;
}
