#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <stdio.h>
#include <sys/stat.h>
#include <openssl/pkcs7.h>
#include <openssl/x509.h>
#include <openssl/objects.h>
#include "ILibParsers.h"
#include "ILibCrypto.h"
#include "ILibRemoteLogging.h"
#include "ILibSimpleDataStore.h"
#include "t.h"

// Not declared in a header
int ILibAsyncSocket_TLSDetect(void *module, char* buffer, int offset, int endPointer);
int ILibWebClient_ParseChunkLength_Test(const char *token, int tokenLen, int *value);
int ILibWebServer_Digest_ParseAuthenticationHeader2(char* value, int valueLen, char **token, int *tokenLen, char **tokenValue, int *tokenValueLen);
void ILibWebServer_Digest_ParseAuthenticationHeader(void* table, char* value, int valueLen);

// Exact-size heap copy so ASan sees any overread
static char* exact_copy(const void *src, size_t len)
{
	char *p = (char*)malloc(len > 0 ? len : 1);
	if (p == NULL) { ILIBCRITICALEXIT(254); }
	if (len > 0) { memcpy(p, src, len); }
	return p;
}

static long file_size(const char *path)
{
	struct stat st;
	return stat(path, &st) == 0 ? (long)st.st_size : -1;
}

static char* read_whole(const char *path, long *len)
{
	FILE *f = fopen(path, "rb");
	char *p;
	*len = file_size(path);
	if (f == NULL || *len < 0) { if (f != NULL) { fclose(f); } *len = -1; return NULL; }
	p = (char*)malloc(*len > 0 ? (size_t)*len : 1);
	if (*len > 0 && fread(p, 1, (size_t)*len, f) != (size_t)*len) { *len = -1; }
	fclose(f);
	return p;
}

// ---- Step 8: datastore compaction must abort on zero-progress reads ----

TEST(test_datastore_compact_truncated)
{
	char dir[] = "/tmp/ilib-native-test-XXXXXX";
	char path[sizeof(dir) + 16];
	char tmppath[sizeof(path) + 8];
	char key[] = "bigkey";
	char *value = (char*)malloc(10000);
	char *before, *after;
	long beforeLen, afterLen;
	ILibSimpleDataStore ds;

	if (mkdtemp(dir) == NULL) { CHECK(!"mkdtemp"); free(value); return; }
	snprintf(path, sizeof(path), "%s/test.db", dir);
	snprintf(tmppath, sizeof(tmppath), "%s.tmp", path);
	memset(value, 'v', 10000);

	alarm(20); // A hang in compaction fails the run
	ds = ILibSimpleDataStore_Create(path);
	CHECK(ds != NULL);
	if (ds != NULL)
	{
		ILibSimpleDataStore_ConfigCompact(ds, 0);
		CHECK_INT(ILibSimpleDataStore_PutEx(ds, key, 6, value, 10000), 0);

		// Control: valid compaction succeeds
		CHECK_INT(ILibSimpleDataStore_Compact(ds), 0);
		CHECK_INT(ILibSimpleDataStore_PutEx(ds, key, 6, value, 10000), 0);

		// Cut the backing file below the indexed value length
		CHECK_INT(truncate(path, file_size(path) - 5000), 0);
		before = read_whole(path, &beforeLen);

		CHECK(ILibSimpleDataStore_Compact(ds) != 0);

		after = read_whole(path, &afterLen);
		CHECK_INT(afterLen, beforeLen);
		if (before != NULL && after != NULL && afterLen == beforeLen) { CHECK_BYTES(before, after, beforeLen); }
		CHECK_INT(file_size(tmppath), -1); // partial temporary file removed
		free(before);
		free(after);
		ILibSimpleDataStore_Close(ds);
	}
	alarm(0);

	unlink(path);
	unlink(tmppath);
	rmdir(dir);
	free(value);
}

// ---- Step 13: file-backed record reads bounded by scratch capacity ----

#define FB_MAXREC 64

static void fb_mkpath(char *dir, char *path, size_t pathSize)
{
	strcpy(dir, "/tmp/ilib-native-fb-XXXXXX");
	if (mkdtemp(dir) == NULL) { CHECK(!"mkdtemp"); }
	snprintf(path, pathSize, "%s/log.bin", dir);
}

static int fb_path_intact(ILibLinkedList_FileBacked_Root *root, const char *path)
{
	void **ptr = (void**)ILibMemory_GetExtraMemory(root, sizeof(ILibLinkedList_FileBacked_Root));
	return strcmp((char*)ptr[1], path) == 0;
}

TEST(test_filebacked_records)
{
	char dir[64], path[128];
	char big[200];
	ILibLinkedList_FileBacked_Root *root;
	ILibLinkedList_FileBacked_Node *n;
	unsigned int second;
	long size;

	memset(big, 'B', sizeof(big));
	fb_mkpath(dir, path, sizeof(path));

	// Valid two-record chain
	root = ILibLinkedList_FileBacked_Create(path, 2048000, FB_MAXREC);
	CHECK(root != NULL);
	if (root == NULL) { rmdir(dir); return; }
	CHECK_INT(ILibLinkedList_FileBacked_AddTail(root, "hello", 5), 0);
	CHECK_INT(ILibLinkedList_FileBacked_AddTail(root, "world!", 6), 0);
	n = ILibLinkedList_FileBacked_ReadNext(root, NULL);
	CHECK(n != NULL);
	if (n != NULL)
	{
		CHECK_INT(n->dataLen, 5);
		CHECK_BYTES(n->data, "hello", 5);
		second = n->next;
		n = ILibLinkedList_FileBacked_ReadNext(root, n);
		CHECK(n != NULL);
		if (n != NULL) { CHECK_INT(n->dataLen, 6); CHECK_BYTES(n->data, "world!", 6); }
	}
	else { second = 0; }
	CHECK(fb_path_intact(root, path));
	ILibLinkedList_FileBacked_Close(root);

	// Truncated payload in second record
	size = file_size(path);
	CHECK_INT(truncate(path, size - 2), 0);
	root = ILibLinkedList_FileBacked_Create(path, 2048000, FB_MAXREC);
	CHECK(root != NULL);
	if (root != NULL)
	{
		n = ILibLinkedList_FileBacked_ReadNext(root, NULL);
		CHECK(n != NULL);
		if (n != NULL) { n = ILibLinkedList_FileBacked_ReadNext(root, n); CHECK(n == NULL); }
		ILibLinkedList_FileBacked_Close(root);
	}

	// Partial header in second record
	CHECK(second > 0);
	CHECK_INT(truncate(path, (off_t)second + 4), 0);
	root = ILibLinkedList_FileBacked_Create(path, 2048000, FB_MAXREC);
	CHECK(root != NULL);
	if (root != NULL)
	{
		n = ILibLinkedList_FileBacked_ReadNext(root, NULL);
		CHECK(n != NULL);
		if (n != NULL) { n = ILibLinkedList_FileBacked_ReadNext(root, n); CHECK(n == NULL); }
		ILibLinkedList_FileBacked_Close(root);
	}
	unlink(path);

	// Capacity edge: scratch holds an 8 byte header plus FB_MAXREC - 8 payload bytes
	root = ILibLinkedList_FileBacked_Create(path, 2048000, FB_MAXREC);
	CHECK(root != NULL);
	if (root != NULL)
	{
		CHECK_INT(ILibLinkedList_FileBacked_AddTail(root, big, FB_MAXREC - 8), 0);
		CHECK_INT(ILibLinkedList_FileBacked_AddTail(root, big, FB_MAXREC - 7), 0);
		n = ILibLinkedList_FileBacked_ReadNext(root, NULL);
		CHECK(n != NULL);
		if (n != NULL) { CHECK_INT(n->dataLen, FB_MAXREC - 8); CHECK_BYTES(n->data, big, FB_MAXREC - 8); n = ILibLinkedList_FileBacked_ReadNext(root, n); CHECK(n == NULL); }
		CHECK(fb_path_intact(root, path));
		ILibLinkedList_FileBacked_Close(root);
	}
	unlink(path);

	// Grossly oversized first record
	root = ILibLinkedList_FileBacked_Create(path, 2048000, FB_MAXREC);
	CHECK(root != NULL);
	if (root != NULL)
	{
		CHECK_INT(ILibLinkedList_FileBacked_AddTail(root, big, sizeof(big)), 0);
		CHECK(ILibLinkedList_FileBacked_ReadNext(root, NULL) == NULL);
		CHECK(fb_path_intact(root, path));
		ILibLinkedList_FileBacked_Close(root);
	}
	unlink(path);
	rmdir(dir);
}

// ---- Step 14: XML short tails ----

TEST(test_xml_short_tails)
{
	static const char *cases[] = { "<", "x", "no delimiter", "<!-", "<!--", "<!-- -", "<!-- --", "<!-- -->", "<a><!-- -" };
	size_t i;
	for (i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i)
	{
		size_t len = strlen(cases[i]);
		char *buf = exact_copy(cases[i], len);
		ILibDestructXMLNodeList(ILibParseXML(buf, 0, (int)len));
		free(buf);
	}
	ILibDestructXMLNodeList(ILibParseXML(NULL, 0, 0));
}

// ---- Step 15: decompressor ----

static char* decompress(const unsigned char *in, int inLen, int outLen)
{
	char *copy = exact_copy(in, (size_t)inLen);
	char *r = ILibDecompressString((unsigned char*)copy, inLen, outLen);
	free(copy);
	return r;
}

TEST(test_decompress)
{
	// literal "ab", then copy 4 bytes from 2 back (overlapping): "ababab"
	static const unsigned char valid[] = { 2, 'a', 'b', 0x84, 0x00 };
	static const unsigned char truncLiteral[] = { 5, 'a' };
	static const unsigned char truncBlock[] = { 2, 'a', 'b', 0x84 };
	static const unsigned char zeroOffset[] = { 1, 'a', 0x04, 0x00 };
	static const unsigned char farOffset[] = { 1, 'a', 0x44, 0x01 };
	static const unsigned char emptyAll[] = { 0, 0x00, 0x00 };
	char *r;

	r = decompress(valid, sizeof(valid), 6);
	CHECK(r != NULL);
	if (r != NULL) { CHECK_BYTES(r, "ababab", 7); free(r); }

	CHECK(decompress(truncLiteral, sizeof(truncLiteral), 6) == NULL);
	CHECK(decompress(truncBlock, sizeof(truncBlock), 6) == NULL);
	CHECK(decompress(valid, 0, 6) == NULL);
	CHECK(decompress(zeroOffset, sizeof(zeroOffset), 6) == NULL);
	CHECK(decompress(farOffset, sizeof(farOffset), 6) == NULL);
	CHECK(decompress(valid, sizeof(valid), 5) == NULL);	// backreference overflows output
	CHECK(decompress(valid, sizeof(valid), 1) == NULL);	// literal overflows output
	CHECK(decompress(valid, sizeof(valid), -1) == NULL);
	CHECK(ILibDecompressString(NULL, 0, 4) == NULL);

	r = decompress(emptyAll, sizeof(emptyAll), 0);
	CHECK(r != NULL);
	if (r != NULL) { CHECK_INT(r[0], 0); free(r); }
	r = decompress(valid, 0, 0); // zero output never reads input
	CHECK(r != NULL);
	free(r);
}

// ---- Step 11: TLS detection needs six bytes ----

TEST(test_tls_detect)
{
	static const char hello[] = { 0x16, 0x03, 0x01, 0x00, 0x00, 0x01 };	// handshake, TLS 1.0, client hello
	size_t n;
	char *buf;

	for (n = 0; n <= 5; ++n)
	{
		buf = exact_copy(hello, n);
		CHECK_INT(ILibAsyncSocket_TLSDetect(NULL, buf, 0, (int)n), 0);
		free(buf);
	}
	buf = exact_copy(hello, 6);
	CHECK_INT(ILibAsyncSocket_TLSDetect(NULL, buf, 0, 6), 1);
	free(buf);

	// Nonzero offsets; endPointer is an end index
	buf = (char*)malloc(8);
	memset(buf, 0, 8);
	memcpy(buf + 2, hello, 6);
	CHECK_INT(ILibAsyncSocket_TLSDetect(NULL, buf, 2, 8), 1);
	free(buf);
	buf = (char*)malloc(7);
	memset(buf, 0, 7);
	memcpy(buf + 2, hello, 5);
	CHECK_INT(ILibAsyncSocket_TLSDetect(NULL, buf, 2, 7), 0);
	CHECK_INT(ILibAsyncSocket_TLSDetect(NULL, buf, 5, 3), 0);
	CHECK_INT(ILibAsyncSocket_TLSDetect(NULL, buf, -1, 7), 0);
	free(buf);
}

// ---- Step 10: chunk length token ----

static int chunk_len(const char *s, int *value)
{
	return ILibWebClient_ParseChunkLength_Test(s, (int)strlen(s), value);
}

TEST(test_chunk_length)
{
	int v = -7;

	CHECK(chunk_len("", &v) != 0);
	CHECK(chunk_len("-1", &v) != 0);
	CHECK(chunk_len("+1", &v) != 0);
	CHECK(chunk_len(" 1", &v) != 0);
	CHECK(chunk_len("1 ", &v) != 0);
	CHECK(chunk_len("xyz", &v) != 0);
	CHECK(chunk_len("1zz", &v) != 0);
	CHECK(chunk_len("0x10", &v) != 0);
	CHECK(chunk_len("80000000", &v) != 0);
	CHECK(chunk_len("FFFFFFFFFFFFFFFFFFFF", &v) != 0);
	CHECK(ILibWebClient_ParseChunkLength_Test(NULL, 0, &v) != 0);
	CHECK_INT(v, -7);

	CHECK_INT(chunk_len("0", &v), 0);
	CHECK_INT(v, 0);
	CHECK_INT(chunk_len("1a", &v), 0);
	CHECK_INT(v, 26);
	CHECK_INT(chunk_len("7FFFFFFF", &v), 0);
	CHECK_INT(v, 0x7FFFFFFF);
	// Extensions are split off by the caller; the token passed in ends before ';'
	CHECK_INT(ILibWebClient_ParseChunkLength_Test("1A;ext=1", 2, &v), 0);
	CHECK_INT(v, 26);
}

// ---- Step 12: Digest header parsing ----

static int digest_value(const char *header, const char *key, char *out, size_t outSize, int *outLen)
{
	char *copy = exact_copy(header, strlen(header));
	void *table = ILibInitHashTree_CaseInSensitive();
	char *val = NULL;
	int valLen = 0, found = 0;

	ILibWebServer_Digest_ParseAuthenticationHeader(table, copy, (int)strlen(header));
	ILibGetEntryEx(table, key, strlen(key), (void**)&val, &valLen);
	if (val != NULL && (size_t)valLen < outSize) { memcpy(out, val, valLen); out[valLen] = 0; *outLen = valLen; found = 1; }
	ILibDestroyHashTree(table);
	free(copy);
	return found;
}

static int digest_token(const char *s)
{
	char *copy = exact_copy(s, strlen(s));
	char *token, *value;
	int tokenLen, valueLen;
	int r = ILibWebServer_Digest_ParseAuthenticationHeader2(copy, (int)strlen(s), &token, &tokenLen, &value, &valueLen);
	free(copy);
	return r;
}

TEST(test_digest_tokens)
{
	char out[64];
	int outLen = 0;
	char *copy, *token, *value;
	int tokenLen, valueLen;

	// Token-level edge cases must not index before/after the value
	CHECK(digest_token("a=") == 0);
	CHECK(digest_token("a=   ") == 0);
	CHECK(digest_token("a=\"") != 0);
	CHECK(digest_token("a='") != 0);
	CHECK(digest_token("a=abc\"") != 0);
	CHECK(digest_token("a=\"abc") != 0);
	CHECK(digest_token("a=\"abc'") != 0);
	CHECK(digest_token("=") == 0);
	CHECK(digest_token("none") != 0);

	copy = exact_copy("a=\"\"", 4);
	CHECK_INT(ILibWebServer_Digest_ParseAuthenticationHeader2(copy, 4, &token, &tokenLen, &value, &valueLen), 0);
	CHECK_INT(valueLen, 0);
	free(copy);
	copy = exact_copy("a=\"xy\"", 6);
	CHECK_INT(ILibWebServer_Digest_ParseAuthenticationHeader2(copy, 6, &token, &tokenLen, &value, &valueLen), 0);
	CHECK_INT(valueLen, 2);
	if (valueLen == 2) { CHECK_BYTES(value, "xy", 2); }
	free(copy);

	// Header-level: scheme required, short headers ignored
	CHECK(!digest_value("", "realm", out, sizeof(out), &outLen));
	CHECK(!digest_value("Dige", "realm", out, sizeof(out), &outLen));
	CHECK(!digest_value("Digest", "realm", out, sizeof(out), &outLen));
	CHECK(!digest_value("Basic realm=\"x\"", "realm", out, sizeof(out), &outLen));
	CHECK(!digest_value("Digestrealm=\"x\"", "realm", out, sizeof(out), &outLen));
	CHECK(!digest_value("Digest ", "realm", out, sizeof(out), &outLen));
	CHECK(digest_value("Digest realm=\"r1\", nonce=\"abc\", empty=\"\", blank=   ", "realm", out, sizeof(out), &outLen));
	CHECK_INT(outLen, 2);
	CHECK(strcmp(out, "r1") == 0);
	CHECK(digest_value("dIgEsT realm=\"r1\", nonce=\"abc\"", "nonce", out, sizeof(out), &outLen));
	CHECK(strcmp(out, "abc") == 0);
}

// ---- Step 6 & 7: crypto ----

static struct util_cert make_test_cert(int bits)
{
	struct util_cert cert;
	memset(&cert, 0, sizeof(cert));
	util_openssl_init();
	CHECK(util_mkCert(NULL, &cert, bits, 10, "native-test", CERTIFICATE_ROOT, NULL) != 0);
	return cert;
}

TEST(test_rsa_encrypt)
{
	struct util_cert cert = make_test_cert(1024);
	char *enc = NULL;
	char data[200];
	int len;

	memset(data, 'd', sizeof(data));
	if (cert.x509 == NULL) { return; }

	len = util_rsaencrypt(cert.x509, data, 10, &enc);
	CHECK_INT(len, 128);
	CHECK(enc != NULL);
	free(enc);
	enc = NULL;

	// Larger than the key: rejected before allocation
	CHECK_INT(util_rsaencrypt(cert.x509, data, 200, &enc), 0);
	CHECK(enc == NULL);
	// Fits the modulus but not OAEP padding: encryption failure frees the output
	CHECK_INT(util_rsaencrypt(cert.x509, data, 100, &enc), 0);
	CHECK(enc == NULL);

	util_freecert(&cert);
}

static int make_p7(int type, X509 *x509, unsigned char **der)
{
	PKCS7 *p7 = PKCS7_new();
	int len;
	PKCS7_set_type(p7, type);
	if (type == NID_pkcs7_signed)
	{
		PKCS7_content_new(p7, NID_pkcs7_data);
		if (x509 != NULL) { PKCS7_add_certificate(p7, x509); }
	}
	*der = NULL;
	len = i2d_PKCS7(p7, der);
	PKCS7_free(p7);
	return len;
}

TEST(test_pkcs7_sizing)
{
	struct util_cert cert = make_test_cert(1024);
	unsigned char *der = NULL;
	char *in;
	char *out;
	int derLen, need, i;

	if (cert.x509 == NULL) { return; }
	derLen = make_p7(NID_pkcs7_signed, cert.x509, &der);
	CHECK(derLen > 0);
	if (derLen <= 0) { util_freecert(&cert); return; }

	in = exact_copy(der, (size_t)derLen);

	// Sizing pass: NULL output, no write, returns payload + NUL
	need = util_from_pkcs7b_string(in, derLen, NULL, 0);
	CHECK(need > 1);
	if (need > 1)
	{
		out = (char*)malloc((size_t)need + 8);

		// Payload-only capacity is not enough for the terminator: sizing result, nothing written
		memset(out, 0xAA, (size_t)need + 8);
		CHECK_INT(util_from_pkcs7b_string(in, derLen, out, need - 1), need);
		for (i = 0; i < need + 8; ++i) { if ((unsigned char)out[i] != 0xAA) { CHECK(!"write on short capacity"); break; } }

		// Payload plus NUL: written, terminator inside capacity
		memset(out, 0xAA, (size_t)need + 8);
		CHECK_INT(util_from_pkcs7b_string(in, derLen, out, need), 0);
		CHECK_INT(out[need - 1], 0);
		CHECK(strncmp(out, "-----BEGIN CERTIFICATE-----", 27) == 0);
		CHECK_INT((unsigned char)out[need], 0xAA);
		free(out);
	}
	free(in);
	OPENSSL_free(der);

	// Wrong PKCS#7 type
	derLen = make_p7(NID_pkcs7_data, NULL, &der);
	CHECK(derLen > 0);
	if (derLen > 0)
	{
		in = exact_copy(der, (size_t)derLen);
		CHECK_INT(util_from_pkcs7b_string(in, derLen, NULL, 0), 0);
		free(in);
	}
	OPENSSL_free(der);

	// Malformed, empty and invalid input
	in = exact_copy("not a pkcs7 blob", 16);
	CHECK_INT(util_from_pkcs7b_string(in, 16, NULL, 0), 0);
	free(in);
	CHECK_INT(util_from_pkcs7b_string("", 0, NULL, 0), 0);
	CHECK_INT(util_from_pkcs7b_string(NULL, 0, NULL, 0), 0);
	CHECK_INT(util_from_pkcs7b_string("abc", -1, NULL, 0), 0);

	util_freecert(&cert);
}

// ---- Steps 2, 4, 5: remote logging ----

typedef struct log_capture
{
	int calls;
	int len;
	char text[8192];
	int terminated;
} log_capture;

static log_capture g_cap;

static void raw_sink(ILibRemoteLogging sender, ILibRemoteLogging_Modules module, ILibRemoteLogging_Flags flags, char *buffer, int bufferLen)
{
	(void)sender; (void)module; (void)flags;
	g_cap.calls++;
	g_cap.len = bufferLen;
	g_cap.terminated = (bufferLen >= 0 && bufferLen < 4096 && buffer[bufferLen] == 0);
	if (bufferLen >= 0 && bufferLen <= (int)sizeof(g_cap.text)) { memcpy(g_cap.text, buffer, (size_t)bufferLen); }
}

static void write_sink(ILibRemoteLogging module, char *data, int dataLen, void *userContext)
{
	(void)module; (void)data; (void)dataLen; (void)userContext;
	g_cap.calls++;
}

static int cmd_calls = 0;
static int cmd_len = -1;
static void cmd_sink(ILibRemoteLogging sender, ILibRemoteLogging_Modules module, unsigned short flags, char *data, int dataLen, void *userContext)
{
	(void)sender; (void)module; (void)flags; (void)data; (void)userContext;
	cmd_calls++;
	cmd_len = dataLen;
}

TEST(test_remote_logging_printf)
{
	ILibRemoteLogging log = ILibRemoteLogging_Create(write_sink);
	char *longStr = (char*)malloc(10001);
	char *expect;

	memset(longStr, 'L', 10000);
	longStr[10000] = 0;

	// Normal
	ILibRemoteLogging_SetRawForward(log, 0, raw_sink);
	memset(&g_cap, 0, sizeof(g_cap));
	ILibRemoteLogging_printf(log, ILibRemoteLogging_Modules_Microstack_Generic, ILibRemoteLogging_Flags_VerbosityLevel_1, "abc%d", 42);
	CHECK_INT(g_cap.calls, 1);
	CHECK_INT(g_cap.len, 5);
	CHECK_BYTES(g_cap.text, "abc42", 5);
	CHECK(g_cap.terminated);

	// Exact capacity: 4095 characters plus NUL fill the buffer
	memset(&g_cap, 0, sizeof(g_cap));
	ILibRemoteLogging_printf(log, ILibRemoteLogging_Modules_Microstack_Generic, ILibRemoteLogging_Flags_VerbosityLevel_1, "%.4095s", longStr);
	CHECK_INT(g_cap.len, 4095);
	CHECK(g_cap.terminated);

	// One byte over, and much longer: clamped to stored bytes
	memset(&g_cap, 0, sizeof(g_cap));
	ILibRemoteLogging_printf(log, ILibRemoteLogging_Modules_Microstack_Generic, ILibRemoteLogging_Flags_VerbosityLevel_1, "%.4096s", longStr);
	CHECK_INT(g_cap.len, 4095);
	memset(&g_cap, 0, sizeof(g_cap));
	ILibRemoteLogging_printf(log, ILibRemoteLogging_Modules_Microstack_Generic, ILibRemoteLogging_Flags_VerbosityLevel_1, "%s", longStr);
	CHECK_INT(g_cap.len, 4095);
	CHECK(g_cap.terminated);
	expect = longStr;
	CHECK_BYTES(g_cap.text, expect, 4095);

	// Non-zero prefix offset: only the remaining capacity is usable
	ILibRemoteLogging_SetRawForward(log, 4090, raw_sink);
	memset(&g_cap, 0, sizeof(g_cap));
	ILibRemoteLogging_printf(log, ILibRemoteLogging_Modules_Microstack_Generic, ILibRemoteLogging_Flags_VerbosityLevel_1, "%s", longStr);
	CHECK_INT(g_cap.len, 4095);

	// Invalid prefix capacity: nothing is formatted or dispatched
	ILibRemoteLogging_SetRawForward(log, 4096, raw_sink);
	memset(&g_cap, 0, sizeof(g_cap));
	ILibRemoteLogging_printf(log, ILibRemoteLogging_Modules_Microstack_Generic, ILibRemoteLogging_Flags_VerbosityLevel_1, "x");
	CHECK_INT(g_cap.calls, 0);
	ILibRemoteLogging_SetRawForward(log, -1, raw_sink);
	ILibRemoteLogging_printf(log, ILibRemoteLogging_Modules_Microstack_Generic, ILibRemoteLogging_Flags_VerbosityLevel_1, "x");
	CHECK_INT(g_cap.calls, 0);

	free(longStr);
	ILibRemoteLogging_Destroy(log);
}

TEST(test_remote_logging_dispatch)
{
	ILibRemoteLogging log = ILibRemoteLogging_Create(write_sink);
	char ctx = 0;
	unsigned short hdr[2];
	char *buf;
	int n;

	ILibRemoteLogging_RegisterCommandSink(log, ILibRemoteLogging_Modules_Microstack_Generic, cmd_sink);
	hdr[0] = htons((unsigned short)ILibRemoteLogging_Modules_Microstack_Generic);
	hdr[1] = 0;

	// Short headers are rejected before any read, no sink, and no session/lock is taken
	for (n = 0; n <= 3; ++n)
	{
		cmd_calls = 0;
		buf = exact_copy(hdr, (size_t)n);
		CHECK_INT(ILibRemoteLogging_Dispatch(log, buf, n, &ctx), 1);
		CHECK_INT(cmd_calls, 0);
		free(buf);
	}
	CHECK_INT(ILibRemoteLogging_Dispatch(log, NULL, 4, &ctx), 1);
	CHECK_INT(ILibRemoteLogging_IsModuleSet(log, ILibRemoteLogging_Modules_Microstack_Generic), 0); // would hang if a lock leaked

	// Valid four byte header reaches the module command sink with an empty payload
	cmd_calls = 0;
	buf = exact_copy(hdr, 4);
	CHECK_INT(ILibRemoteLogging_Dispatch(log, buf, 4, &ctx), 0);
	CHECK_INT(cmd_calls, 1);
	CHECK_INT(cmd_len, 0);
	free(buf);

	ILibRemoteLogging_Destroy(log);
}

TEST(test_remote_logging_logger_command)
{
	char dir[] = "/tmp/ilib-native-log-XXXXXX";
	char path[128];
	ILibRemoteLogging log = ILibRemoteLogging_Create(write_sink);
	ILibTransport *ft;
	unsigned short hdr[3];
	char *buf;

	if (mkdtemp(dir) == NULL) { CHECK(!"mkdtemp"); return; }
	snprintf(path, sizeof(path), "%s/rl.bin", dir);
	ft = ILibRemoteLogging_CreateFileTransport(log, ILibRemoteLogging_Modules_UNKNOWN, ILibRemoteLogging_Flags_NONE, path, -1);
	CHECK(ft != NULL);
	if (ft != NULL)
	{
		hdr[0] = htons((unsigned short)ILibRemoteLogging_Modules_Logger);
		hdr[1] = htons((unsigned short)ILibRemoteLogging_Command_Logger_Flags_ENABLE);

		// ENABLE without its payload byte: rejected without reading data[0], lock released
		buf = exact_copy(hdr, 4);
		CHECK_INT(ILibRemoteLogging_Dispatch(log, buf, 4, ft), 0);
		free(buf);
		CHECK_INT(ILibRemoteLogging_IsModuleSet(log, ILibRemoteLogging_Modules_Logger), 0);

		// ENABLE with a one byte payload (query state = 3)
		((char*)hdr)[4] = 3;
		buf = exact_copy(hdr, 5);
		CHECK_INT(ILibRemoteLogging_Dispatch(log, buf, 5, ft), 0);
		free(buf);
		CHECK_INT(ILibRemoteLogging_IsModuleSet(log, ILibRemoteLogging_Modules_Logger), 0);

		ILibTransport_Close(ft);
	}
	ILibRemoteLogging_Destroy(log);
	unlink(path);
	rmdir(dir);
}

void test_microstack_fixes(void)
{
	test_datastore_compact_truncated();
	test_filebacked_records();
	test_xml_short_tails();
	test_decompress();
	test_tls_detect();
	test_chunk_length();
	test_digest_tokens();
	test_rsa_encrypt();
	test_pkcs7_sizing();
	test_remote_logging_printf();
	test_remote_logging_dispatch();
	test_remote_logging_logger_command();
}
