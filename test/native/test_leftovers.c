#include <stdlib.h>
#include <stdint.h>
#include <netinet/in.h>
#include "t.h"
#include "meshcore/KVM/kvm_crc.h"

int ILibTURN_CreateXORMappedAddress(struct sockaddr_in6 *endpoint, char *buffer, char *transactionID);

TEST(test_leftovers)
{
	struct sockaddr_in6 endpoint, original;
	union { uint32_t words[5]; unsigned char bytes[20]; } output, again, expected;
	char transaction[12] = "abcdefghijkl";
	unsigned char material[16];
	uint32_t cookie = 0x2112A442;
	uint16_t port;
	int i;
	memset(&endpoint, 0, sizeof(endpoint));
	endpoint.sin6_family = AF_INET6;
	endpoint.sin6_port = htons(4321);
	endpoint.sin6_scope_id = 17;
	endpoint.sin6_flowinfo = 42;
	for (i = 0; i < 16; ++i) { endpoint.sin6_addr.s6_addr[i] = (unsigned char)(i * 13 + 7); }
	original = endpoint;
	memcpy(material, &cookie, 4);
	memcpy(material + 4, transaction, 12);
	expected.bytes[0] = 0;
	expected.bytes[1] = 2;
	port = htons(4321 ^ 0x2112);
	memcpy(expected.bytes + 2, &port, 2);
	for (i = 0; i < 16; ++i)
	{
		expected.bytes[4 + i] = original.sin6_addr.s6_addr[i] ^ material[htonl(16) == 16 ? i : 15 - i];
	}
	CHECK_INT(ILibTURN_CreateXORMappedAddress(&endpoint, (char *)output.bytes, transaction), 20);
	CHECK_BYTES(&endpoint, &original, sizeof(endpoint));
	CHECK_BYTES(output.bytes, expected.bytes, 20);
	CHECK_INT(ILibTURN_CreateXORMappedAddress(&endpoint, (char *)again.bytes, transaction), 20);
	CHECK_BYTES(output.bytes, again.bytes, 20);
	CHECK_BYTES(&endpoint, &original, sizeof(endpoint));
	memset(&endpoint, 0, sizeof(endpoint));
	((struct sockaddr_in *)&endpoint)->sin_family = AF_INET;
	((struct sockaddr_in *)&endpoint)->sin_port = htons(4321);
	((struct sockaddr_in *)&endpoint)->sin_addr.s_addr = htonl(0xc0000201);
	expected.bytes[1] = 1;
	expected.words[1] = htonl(0xc0000201 ^ cookie);
	CHECK_INT(ILibTURN_CreateXORMappedAddress(&endpoint, (char *)output.bytes, transaction), 8);
	CHECK_BYTES(output.bytes, expected.bytes, 8);
	for (i = 1; i <= 7; ++i)
	{
		unsigned char *bytes = malloc(i);
		uint32_t reference = 0;
		int j;
		CHECK(bytes != NULL);
		if (bytes == NULL) { continue; }
		memset(bytes, 0xa7, i);
		for (j = 0; j < i; j += 4)
		{
			uint32_t word = 0;
			memcpy(&word, bytes + j, i - j < 4 ? i - j : 4);
			reference = reference * 16777619U ^ word;
		}
		CHECK_INT(kvm_crc_row(0, bytes, i), reference);
		free(bytes);
	}
	{
		unsigned char *pixels = malloc(6);
		CHECK(pixels != NULL);
		if (pixels == NULL) { return; }
		memset(pixels, 0x7b, 6);
		CHECK_INT(kvm_crc_tile(pixels, 6, 2, 0, 0, 2, 1), kvm_crc_row(0, pixels, 6));
		CHECK_INT(kvm_crc_tile(pixels, 6, 2, 0, 1, 2, 1), 0);
		CHECK_INT(kvm_crc_tile(pixels, 6, 2, -1, 0, 2, 1), 0);
		free(pixels);
	}
}
