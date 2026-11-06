#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "ILibParsers.h"
#include "ILibCrypto.h"
#include "ILibWebServer.h"
#include "t.h"

// Real functions under test; the first two are not declared in ILibWebServer.h
int ILibWebServer_Digest_IsCorrectRealmAndNonce(struct ILibWebServer_Session *session, char* realm, int realmLen);
void ILibWebServer_Digest_CalculateNonce(struct ILibWebServer_Session *session, long long expiration, char* buffer);
ILibWebServer_Session* ILibWebServer_NativeTest_CreateDigestSession(const char* method, const char* authorization);
void ILibWebServer_NativeTest_DestroyDigestSession(ILibWebServer_Session* session);

#define DIGEST_REALM "native-test-realm"
#define DIGEST_USER "alice"
#define DIGEST_PASSWORD "s3cret"
#define DIGEST_URI "/login"
#define DIGEST_METHOD "GET"

// Fixed expected nonce for the fixture session, plus the opaque block (hex of the expiration) that selects it
static void digest_fixture(char* nonce, char* opaque)
{
	ILibWebServer_Session fake;
	long long expiration = ILibGetUptime() + 3600000LL;

	memset(&fake, 0, sizeof(fake));
	fake.Parent = NULL; // Must match the Parent set by ILibWebServer_NativeTest_CreateDigestSession
	ILibWebServer_Digest_CalculateNonce(&fake, expiration, nonce);
	nonce[32] = 0;
	util_tohex((char*)&expiration, 8, opaque);
	opaque[16] = 0;
}

static void digest_expected_response(const char* nonce, char* response)
{
	char ha1[64], ha2[64], tmp[256];
	int l;

	l = snprintf(tmp, sizeof(tmp), "%s:%s:%s", DIGEST_USER, DIGEST_REALM, DIGEST_PASSWORD);
	util_md5hex(tmp, l, ha1);
	l = snprintf(tmp, sizeof(tmp), "%s:%s", DIGEST_METHOD, DIGEST_URI);
	util_md5hex(tmp, l, ha2);
	l = snprintf(tmp, sizeof(tmp), "%.32s:%.32s:%.32s", ha1, nonce, ha2);
	util_md5hex(tmp, l, response);
	response[32] = 0;
}

// Values are copied with exactly the declared length; NULL omits the field
static ILibWebServer_Session* digest_session(const char* nonce, int nonceLen, const char* response, int responseLen, const char* opaque)
{
	char header[1024];
	int n = snprintf(header, sizeof(header), "Digest username=\"%s\", realm=\"%s\", uri=\"%s\"", DIGEST_USER, DIGEST_REALM, DIGEST_URI);

	if (nonce != NULL) { n += snprintf(header + n, sizeof(header) - n, ", nonce=\"%.*s\"", nonceLen, nonce); }
	if (response != NULL) { n += snprintf(header + n, sizeof(header) - n, ", response=\"%.*s\"", responseLen, response); }
	snprintf(header + n, sizeof(header) - n, ", opaque=\"%s\"", opaque);
	return ILibWebServer_NativeTest_CreateDigestSession(DIGEST_METHOD, header);
}

// Builds a value of the requested length from the valid one: truncated, or padded with 'x'
static void resize_value(const char* valid, int len, char* out)
{
	int i;
	for (i = 0; i < len; ++i) { out[i] = i < 32 ? valid[i] : 'x'; }
	out[len] = 0;
}

TEST(test_digest_nonce_lengths)
{
	static const int lengths[] = { 0, 1, 31, 32, 33 };
	char nonce[33], opaque[17], value[40];
	size_t i;

	digest_fixture(nonce, opaque);
	for (i = 0; i < sizeof(lengths) / sizeof(lengths[0]); ++i)
	{
		ILibWebServer_Session* s;
		resize_value(nonce, lengths[i], value);
		s = digest_session(value, lengths[i], "x", 1, opaque);
		CHECK_INT(ILibWebServer_Digest_IsCorrectRealmAndNonce(s, DIGEST_REALM, (int)strlen(DIGEST_REALM)), lengths[i] == 32 ? 1 : 0);
		ILibWebServer_NativeTest_DestroyDigestSession(s);
	}
}

TEST(test_digest_nonce_wrong_byte_and_missing)
{
	char nonce[33], opaque[17], value[40];
	ILibWebServer_Session* s;

	digest_fixture(nonce, opaque);

	memcpy(value, nonce, 33);
	value[31] = value[31] == 'a' ? 'b' : 'a';
	s = digest_session(value, 32, "x", 1, opaque);
	CHECK_INT(ILibWebServer_Digest_IsCorrectRealmAndNonce(s, DIGEST_REALM, (int)strlen(DIGEST_REALM)), 0);
	ILibWebServer_NativeTest_DestroyDigestSession(s);

	// Missing nonce token: must reject, not read an uninitialised length or NULL pointer
	s = digest_session(NULL, 0, "x", 1, opaque);
	CHECK_INT(ILibWebServer_Digest_IsCorrectRealmAndNonce(s, DIGEST_REALM, (int)strlen(DIGEST_REALM)), 0);
	ILibWebServer_NativeTest_DestroyDigestSession(s);
}

TEST(test_digest_response_lengths)
{
	static const int lengths[] = { 0, 1, 31, 32, 33 };
	char nonce[33], opaque[17], response[33], value[40];
	size_t i;

	digest_fixture(nonce, opaque);
	digest_expected_response(nonce, response);
	for (i = 0; i < sizeof(lengths) / sizeof(lengths[0]); ++i)
	{
		ILibWebServer_Session* s;
		resize_value(response, lengths[i], value);
		s = digest_session(nonce, 32, value, lengths[i], opaque);
		// Populate the digest table the way the server does before validating the password
		CHECK_INT(ILibWebServer_Digest_IsCorrectRealmAndNonce(s, DIGEST_REALM, (int)strlen(DIGEST_REALM)), 1);
		CHECK_INT(ILibWebServer_Digest_ValidatePassword(s, DIGEST_PASSWORD, (int)strlen(DIGEST_PASSWORD)), lengths[i] == 32 ? 1 : 0);
		ILibWebServer_NativeTest_DestroyDigestSession(s);
	}
}

TEST(test_digest_response_wrong_byte_and_missing)
{
	char nonce[33], opaque[17], response[33], value[40];
	ILibWebServer_Session* s;

	digest_fixture(nonce, opaque);
	digest_expected_response(nonce, response);

	memcpy(value, response, 33);
	value[31] = value[31] == 'a' ? 'b' : 'a';
	s = digest_session(nonce, 32, value, 32, opaque);
	CHECK_INT(ILibWebServer_Digest_IsCorrectRealmAndNonce(s, DIGEST_REALM, (int)strlen(DIGEST_REALM)), 1);
	CHECK_INT(ILibWebServer_Digest_ValidatePassword(s, DIGEST_PASSWORD, (int)strlen(DIGEST_PASSWORD)), 0);
	ILibWebServer_NativeTest_DestroyDigestSession(s);

	s = digest_session(nonce, 32, NULL, 0, opaque);
	CHECK_INT(ILibWebServer_Digest_IsCorrectRealmAndNonce(s, DIGEST_REALM, (int)strlen(DIGEST_REALM)), 1);
	CHECK_INT(ILibWebServer_Digest_ValidatePassword(s, DIGEST_PASSWORD, (int)strlen(DIGEST_PASSWORD)), 0);
	ILibWebServer_NativeTest_DestroyDigestSession(s);
}

void test_digest(void)
{
	test_digest_nonce_lengths();
	test_digest_nonce_wrong_byte_and_missing();
	test_digest_response_lengths();
	test_digest_response_wrong_byte_and_missing();
}
