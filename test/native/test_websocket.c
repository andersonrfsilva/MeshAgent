#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <limits.h>
#include "ILibParsers.h"
#include "ILibWebClient.h"
#include "ILibWebServer.h"
#include "t.h"

// Fixture hooks compiled into ILibWebClient.c / ILibWebServer.c under ILIB_NATIVE_TESTS
void* ILibWebClient_NativeTest_CreateWebSocket(ILibWebClient_OnResponse onResponse, int maxBuffer, int initialBufferSize, void *user);
void ILibWebClient_NativeTest_SetFragmentState(void *obj, int index, int bufferSize);
int ILibWebClient_NativeTest_GetFragmentBufferSize(void *obj);
int ILibWebClient_NativeTest_ProcessWebSocketData(void *obj, char *buffer, int offset, int length);
void ILibWebClient_NativeTest_DestroyWebSocket(void *obj);
ILibWebServer_Session* ILibWebServer_NativeTest_CreateSession(ILibWebServer_Session_OnReceive onReceive, int maxBuffer, int initialBufferSize, void *user);
void ILibWebServer_NativeTest_SetFragmentState(ILibWebServer_Session *ws, int index, int bufferSize);
int ILibWebServer_NativeTest_GetFragmentBufferSize(ILibWebServer_Session *ws);
void ILibWebServer_NativeTest_DestroySession(ILibWebServer_Session *ws);
int ILibWebServer_ProcessWebSocketData(struct ILibWebServer_Session *ws, char* buffer, int offset, int length);

#define WS_HARD_LIMIT (64 * 1024 * 1024)
#define WS_STATUS_COMPLETE 0	// ReceiveStatus_MoreDataToBeReceived / DoneFlag_NotDone
#define WS_STATUS_PARTIAL 10
#define WS_STATUS_LASTPARTIAL 11
#define WS_MAX_CALLS 8

typedef struct ws_capture
{
	char *data;
	size_t len;
	int calls;
	int status[WS_MAX_CALLS];
	int length[WS_MAX_CALLS];
} ws_capture;

static void capture_add(ws_capture *c, char *body, int len, int status)
{
	if (len > 0)
	{
		c->data = (char*)realloc(c->data, c->len + (size_t)len);
		memcpy(c->data + c->len, body, (size_t)len);
		c->len += (size_t)len;
	}
	if (c->calls < WS_MAX_CALLS) { c->status[c->calls] = status; c->length[c->calls] = len; }
	++c->calls;
}

static void client_cb(ILibWebClient_StateObject s, int intr, struct packetheader *h, char *body, int *begin, int end, ILibWebClient_ReceiveStatus status, void *user1, void *user2, int *pause)
{
	(void)s; (void)intr; (void)h; (void)begin; (void)user2; (void)pause;
	capture_add((ws_capture*)user1, body, end, (int)status);
}

static void server_cb(struct ILibWebServer_Session *s, int intr, struct packetheader *h, char *body, int *begin, int end, ILibWebServer_DoneFlag done)
{
	(void)intr; (void)h; (void)begin;
	capture_add((ws_capture*)s->User, body, end, (int)done);
}

// One fixture over either the native client parser or the native server parser
typedef struct ws_target
{
	int isClient;
	void *obj;
	ws_capture cap;
} ws_target;

static void target_init(ws_target *t, int isClient, int maxBuffer, int initialBuffer)
{
	memset(t, 0, sizeof(*t));
	t->isClient = isClient;
	t->obj = isClient ? ILibWebClient_NativeTest_CreateWebSocket(client_cb, maxBuffer, initialBuffer, &t->cap)
		: (void*)ILibWebServer_NativeTest_CreateSession(server_cb, maxBuffer, initialBuffer, &t->cap);
}

static void target_free(ws_target *t)
{
	if (t->isClient) { ILibWebClient_NativeTest_DestroyWebSocket(t->obj); } else { ILibWebServer_NativeTest_DestroySession((ILibWebServer_Session*)t->obj); }
	free(t->cap.data);
}

static int target_process(ws_target *t, char *buffer, int offset, int length)
{
	return(t->isClient ? ILibWebClient_NativeTest_ProcessWebSocketData(t->obj, buffer, offset, length) : ILibWebServer_ProcessWebSocketData((ILibWebServer_Session*)t->obj, buffer, offset, length));
}

static void target_set_state(ws_target *t, int index, int bufferSize)
{
	if (t->isClient) { ILibWebClient_NativeTest_SetFragmentState(t->obj, index, bufferSize); } else { ILibWebServer_NativeTest_SetFragmentState((ILibWebServer_Session*)t->obj, index, bufferSize); }
}

static int target_buffer_size(ws_target *t)
{
	return(t->isClient ? ILibWebClient_NativeTest_GetFragmentBufferSize(t->obj) : ILibWebServer_NativeTest_GetFragmentBufferSize((ILibWebServer_Session*)t->obj));
}

static unsigned char pattern_byte(size_t k) { return((unsigned char)((k * 7 + 3) & 0xFF)); }

// Writes the header (and mask key) for a frame; returns the header size. Payload is not written.
static size_t write_header(char *out, int fin, int opcode, int masked, unsigned long long plen)
{
	size_t n = 2;
	out[0] = (char)((fin ? 0x80 : 0) | opcode);
	if (plen < 126) { out[1] = (char)plen; }
	else if (plen <= 0xFFFF) { out[1] = 126; out[2] = (char)(plen >> 8); out[3] = (char)plen; n = 4; }
	else
	{
		int k;
		out[1] = 127;
		for (k = 0; k < 8; ++k) { out[2 + k] = (char)(plen >> (56 - 8 * k)); }
		n = 10;
	}
	if (masked) { out[1] |= (char)0x80; out[n] = 0x11; out[n + 1] = 0x22; out[n + 2] = 0x33; out[n + 3] = (char)0x44; n += 4; }
	return(n);
}

// Builds an exact-size heap frame whose payload continues the global pattern at patternStart
static char* make_frame(int fin, int opcode, int masked, size_t plen, size_t patternStart, size_t prefix, size_t *totalOut)
{
	char hdr[16];
	size_t h = write_header(hdr, fin, opcode, masked, plen);
	size_t total = prefix + h + plen;
	char *buf = (char*)malloc(total);
	size_t k;

	memset(buf, 0xEE, prefix);
	memcpy(buf + prefix, hdr, h);
	for (k = 0; k < plen; ++k)
	{
		unsigned char b = pattern_byte(patternStart + k);
		buf[prefix + h + k] = masked ? (char)(b ^ (unsigned char)hdr[h - 4 + (k % 4)]) : (char)b;
	}
	*totalOut = total;
	return(buf);
}

static void check_pattern(const ws_capture *c, size_t len)
{
	size_t k;
	int ok = c->len == len;
	for (k = 0; ok && k < len; ++k) { if ((unsigned char)c->data[k] != pattern_byte(k)) { ok = 0; } }
	CHECK(ok);
}

// Feeds a 10 KiB non-final binary frame, then a 200 KiB final continuation, through one parser
static void feed_two_frames(ws_target *t, size_t prefix, int masked)
{
	size_t n1, n2;
	char *f1 = make_frame(0, 2, masked, 10240, 0, prefix, &n1);
	char *f2 = make_frame(1, 0, masked, 204800, 10240, prefix, &n2);
	int r1 = target_process(t, f1, (int)prefix, (int)n1);
	int r2 = target_process(t, f2, (int)prefix, (int)n2);

	CHECK_INT(r1, (long long)n1);
	CHECK_INT(r2, (long long)n2);
	free(f1);
	free(f2);
}

TEST(test_websocket_reassembly_large_continuation)
{
	int isClient, variant;
	size_t prefix;

	for (isClient = 0; isClient < 2; ++isClient)
	{
		for (prefix = 0; prefix <= 5; prefix += 5)
		{
			// variant 0: initial capacity 4096; 1: zero initial capacity; 2: maximum exactly the message size
			for (variant = 0; variant < 3; ++variant)
			{
				ws_target t;
				target_init(&t, isClient, variant == 2 ? 215040 : 262144, variant == 1 ? 0 : 4096);
				feed_two_frames(&t, prefix, !isClient);
				CHECK_INT(t.cap.calls, 1);
				CHECK_INT(t.cap.status[0], WS_STATUS_COMPLETE);
				CHECK_INT(t.cap.length[0], 215040);
				check_pattern(&t.cap, 215040);
				target_free(&t);
			}
		}
	}

	// Masked frames are accepted by the client parser too
	{
		ws_target t;
		target_init(&t, 1, 262144, 4096);
		feed_two_frames(&t, 3, 1);
		CHECK_INT(t.cap.calls, 1);
		CHECK_INT(t.cap.length[0], 215040);
		check_pattern(&t.cap, 215040);
		target_free(&t);
	}
}

TEST(test_websocket_small_configured_maximum_streams)
{
	int isClient;

	for (isClient = 0; isClient < 2; ++isClient)
	{
		ws_target t;
		target_init(&t, isClient, 65536, 4096);
		feed_two_frames(&t, 0, !isClient);
		// The buffered 10 KiB is flushed once as Partial, then the oversized frame is delivered directly
		CHECK_INT(t.cap.calls, 2);
		CHECK_INT(t.cap.status[0], WS_STATUS_PARTIAL);
		CHECK_INT(t.cap.length[0], 10240);
		CHECK_INT(t.cap.status[1], WS_STATUS_LASTPARTIAL);
		CHECK_INT(t.cap.length[1], 204800);
		check_pattern(&t.cap, 215040);
		CHECK(target_buffer_size(&t) <= 65536);
		target_free(&t);

		// A later message must reassemble normally again
		target_init(&t, isClient, 65536, 4096);
		feed_two_frames(&t, 0, !isClient);
		target_free(&t);
	}
}

TEST(test_websocket_zero_maximum_is_unbuffered)
{
	int isClient;

	for (isClient = 0; isClient < 2; ++isClient)
	{
		ws_target t;
		target_init(&t, isClient, 0, 0);
		feed_two_frames(&t, 0, !isClient);
		CHECK_INT(t.cap.calls, 2);
		CHECK_INT(t.cap.status[0], WS_STATUS_PARTIAL);
		CHECK_INT(t.cap.length[0], 10240);
		CHECK_INT(t.cap.status[1], WS_STATUS_LASTPARTIAL);
		CHECK_INT(t.cap.length[1], 204800);
		check_pattern(&t.cap, 215040);
		target_free(&t);
	}
}

TEST(test_websocket_truncated_headers)
{
	int isClient;
	size_t prefix;

	for (isClient = 0; isClient < 2; ++isClient)
	{
		for (prefix = 0; prefix <= 3; prefix += 3)
		{
			ws_target t;
			size_t total, avail;
			char *f;
			int masked = !isClient;

			target_init(&t, isClient, 262144, 4096);

			// 2-byte header cut after one byte
			f = make_frame(1, 2, 0, 5, 0, prefix, &total);
			CHECK_INT(target_process(&t, f, (int)prefix, (int)prefix + 1), (long long)prefix);
			free(f);

			// 16-bit extended length cut at every shorter size, then the mask and payload cut
			f = make_frame(1, 2, masked, 300, 0, prefix, &total);
			for (avail = 2; avail < total - prefix; avail += 37)
			{
				char *exact = (char*)malloc(prefix + avail);
				memcpy(exact, f, prefix + avail);
				CHECK_INT(target_process(&t, exact, (int)prefix, (int)(prefix + avail)), (long long)prefix);
				free(exact);
			}
			free(f);

			// 64-bit extended length cut inside the 8 length bytes
			f = make_frame(1, 2, masked, 70000, 0, prefix, &total);
			for (avail = 2; avail < 14 && avail < total - prefix; ++avail)
			{
				char *exact = (char*)malloc(prefix + avail);
				memcpy(exact, f, prefix + avail);
				CHECK_INT(target_process(&t, exact, (int)prefix, (int)(prefix + avail)), (long long)prefix);
				free(exact);
			}
			free(f);

			// Short frame with the mask key cut in half
			if (masked)
			{
				f = make_frame(1, 2, 1, 5, 0, prefix, &total);
				CHECK_INT(target_process(&t, f, (int)prefix, (int)prefix + 4), (long long)prefix);
				free(f);
			}

			CHECK_INT(t.cap.calls, 0);
			target_free(&t);
		}
	}
}

TEST(test_websocket_declared_length_limits)
{
	static const unsigned long long declared[] = { (unsigned long long)INT_MAX - 8, (unsigned long long)INT_MAX, (unsigned long long)INT_MAX + 1, (unsigned long long)WS_HARD_LIMIT + 1, 0xFFFFFFFFFFFFFFFFULL };
	int isClient;
	size_t d, prefix;

	for (isClient = 0; isClient < 2; ++isClient)
	{
		for (prefix = 0; prefix <= 3; prefix += 3)
		{
			int masked = !isClient;
			for (d = 0; d < sizeof(declared) / sizeof(declared[0]); ++d)
			{
				ws_target t;
				char hdr[16];
				size_t h = write_header(hdr, 1, 2, masked, declared[d]);
				char *exact = (char*)malloc(prefix + h); // Only the header exists: payload bytes must never be touched
				int len = (int)(prefix + h);

				memset(exact, 0xEE, prefix);
				memcpy(exact + prefix, hdr, h);
				target_init(&t, isClient, 262144, 4096);
				// Rejected frames report everything consumed and deliver nothing
				CHECK_INT(target_process(&t, exact, (int)prefix, len), len);
				CHECK_INT(t.cap.calls, 0);
				target_free(&t);
				free(exact);
			}

			// Exactly the hard limit is not rejected, it just waits for its payload
			{
				ws_target t;
				char hdr[16];
				size_t h = write_header(hdr, 1, 2, masked, WS_HARD_LIMIT);
				char *exact = (char*)malloc(prefix + h);

				memset(exact, 0xEE, prefix);
				memcpy(exact + prefix, hdr, h);
				target_init(&t, isClient, 262144, 4096);
				CHECK_INT(target_process(&t, exact, (int)prefix, (int)(prefix + h)), (long long)prefix);
				CHECK_INT(t.cap.calls, 0);
				target_free(&t);
				free(exact);
			}
		}
	}
}

TEST(test_websocket_assembly_hard_limit)
{
	int isClient;

	for (isClient = 0; isClient < 2; ++isClient)
	{
		ws_target t;
		size_t total;
		char *f;
		int masked = !isClient;

		// Configured maximum above the hard limit; 64 MiB - 1 buffered in a 64 MiB buffer
		target_init(&t, isClient, 2 * WS_HARD_LIMIT, 4096);
		target_set_state(&t, WS_HARD_LIMIT - 1, WS_HARD_LIMIT);

		// One more byte fits exactly
		f = make_frame(0, 0, masked, 1, 0, 0, &total);
		CHECK_INT(target_process(&t, f, 0, (int)total), (long long)total);
		free(f);
		CHECK_INT(t.cap.calls, 0);
		CHECK_INT(target_buffer_size(&t), WS_HARD_LIMIT);

		// Another byte is one over the limit: rejected before any copy
		f = make_frame(0, 0, masked, 1, 0, 0, &total);
		CHECK_INT(target_process(&t, f, 0, (int)total), (long long)total);
		free(f);
		CHECK_INT(t.cap.calls, 0);
		CHECK_INT(target_buffer_size(&t), WS_HARD_LIMIT);
		target_free(&t);
	}
}

void test_websocket(void)
{
	test_websocket_reassembly_large_continuation();
	test_websocket_small_configured_maximum_streams();
	test_websocket_zero_maximum_is_unbuffered();
	test_websocket_truncated_headers();
	test_websocket_declared_length_limits();
	test_websocket_assembly_hard_limit();
}
