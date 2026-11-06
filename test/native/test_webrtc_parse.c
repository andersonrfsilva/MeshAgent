#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <arpa/inet.h>
#include <netinet/in.h>
#include "ILibParsers.h"
#include "ILibCrypto.h"
#include "t.h"

// Seams compiled into microstack/ILibWebRTC.c and microstack/ILibWrapperWebRTC.c under ILIB_NATIVE_TESTS
int ILibNativeTest_SctpValidate(const char *buffer, int bufferLength);
void* ILibNativeTest_SctpFixtureCreate(void);
void ILibNativeTest_SctpFixtureDestroy(void *fixture);
void ILibNativeTest_SctpProcess(void *fixture, char *buffer, int bufferLength);
int ILibNativeTest_SctpSentLength(void);
const char* ILibNativeTest_SctpSentBytes(void);
long long ILibNativeTest_SctpGet(void *fixture, const char *field);
void ILibNativeTest_SctpStreamData(void *fixture, unsigned short streamId, int pid, char *data, int datalen);
int ILibNativeTest_OpenCallbackCount(void);
const char* ILibNativeTest_OpenCallbackLabel(void);
int ILibNativeTest_OpenCallbackLength(void);
int ILibNativeTest_CollectChannelIds(int entries, unsigned short **ids);
void* ILibNativeTest_StunCreate(void);
void ILibNativeTest_StunDestroy(void *fixture);
void ILibNativeTest_StunSetIce(void *fixture, int slot, int dtlsSession);
void ILibNativeTest_StunSetDtlsSession(void *fixture, int slot);
int ILibNativeTest_StunCandidateResponded(void *fixture, int slot);
int ILibNativeTest_StunProcess(void *fixture, char *buffer, int bufferLength);
void* ILibNativeTest_TurnCreate(void);
void ILibNativeTest_TurnDestroy(void *fixture);
void ILibNativeTest_TurnSetCredentials(void *fixture, const char *username, int usernameLen, const char *password, int passwordLen, const char *realm, int realmLen, const char *nonce, int nonceLen);
void ILibNativeTest_TurnGenerateIntegrityKey(void *fixture, char *integrityKey);
char* ILibNativeTest_TurnBuildAllocateRetry(void *fixture, char *nonce, int nonceLen, char *realm, int realmLen, int *packetLen);
char* ILibNativeTest_TurnBuildRefresh(void *fixture, int *packetLen);
char* ILibNativeTest_TurnBuildCreatePermission(void *fixture, struct sockaddr_in6* permissions, int permissionsLength, int *packetLen);
char* ILibNativeTest_TurnBuildSendIndication(struct sockaddr_in6* remotePeer, char *data, int length, int *packetLen);
char* ILibNativeTest_TurnBuildChannelBinding(void *fixture, unsigned short channelNumber, struct sockaddr_in6* remotePeer, int *packetLen);
void ILibNativeTest_TurnOnData(void *fixture, char *buffer, int *beginPointer, int endPointer);
int ILibNativeTest_TurnChannelCount(void);
int ILibNativeTest_TurnChannelNumber(void);
int ILibNativeTest_TurnChannelOffset(void);
int ILibNativeTest_TurnChannelLength(void);
void ILibNativeTest_TurnChannelToStun(void *stunFixture, void *turnFixture, unsigned short channelNumber, char *buffer, int bufferLength);
extern int ILibNativeTest_TurnStunDispatchCount;
char* ILibNativeTest_SdpToBlock(char *sdp, int sdpLen, char **username, char **password);
void* ILibNativeTest_WrapperCreate(void);
int ILibNativeTest_WrapperReplaceRemoteOffer(void *connection, char *offer, int offerLen);
char* ILibNativeTest_WrapperRemoteBlock(void *connection);
char* ILibNativeTest_WrapperRemoteUsername(void *connection);
char* ILibNativeTest_WrapperRemotePassword(void *connection);
int ILibNativeTest_WrapperReplacementMarker(void *connection);
void ILibNativeTest_WrapperDestroy(void *connection);

#define STUN_ATTRIB_USERNAME 0x0006
#define STUN_ATTRIB_MESSAGE_INTEGRITY 0x0008
#define STUN_ATTRIB_XOR_PEER_ADDRESS 0x0012
#define STUN_ATTRIB_DATA 0x0013
#define STUN_ATTRIB_REALM 0x0014
#define STUN_ATTRIB_NONCE 0x0015
#define STUN_ATTRIB_REQUESTED_TRANSPORT 0x0019
#define STUN_ATTRIB_FINGERPRINT 0x8028
#define TURN_CHANNEL_NUMBER 0x000C

// The tests below hand malformed packets of exact size to production code, so ASan reports any access outside of the declared packet.

static void put16(unsigned char *p, size_t off, unsigned int v) { p[off] = (unsigned char)(v >> 8); p[off + 1] = (unsigned char)v; }
static void put32(unsigned char *p, size_t off, unsigned int v) { put16(p, off, v >> 16); put16(p, off + 2, v & 0xFFFF); }
static unsigned int get16(const unsigned char *p, size_t off) { return (unsigned int)((p[off] << 8) | p[off + 1]); }

static unsigned char* exact_copy(const unsigned char *src, size_t n)
{
	unsigned char *r = (unsigned char*)malloc(n == 0 ? 1 : n);
	if (r == NULL) { abort(); }
	if (n > 0) { memcpy(r, src, n); }
	return r;
}

// Builds an SCTP packet from the common header (ports, zero tag, zero checksum) and 'body', in an exact size allocation
static unsigned char* sctp_packet(const unsigned char *body, size_t bodyLen, int *packetLen)
{
	unsigned char *r = (unsigned char*)calloc(12 + bodyLen, 1);
	if (r == NULL) { abort(); }
	put16(r, 0, 5000);
	put16(r, 2, 5000);
	if (bodyLen > 0) { memcpy(r + 12, body, bodyLen); }
	*packetLen = (int)(12 + bodyLen);
	return r;
}

// Fills a chunk header at 'p'. 'declared' is the length written on the wire, which tests may make wrong on purpose.
static void chunk_header(unsigned char *p, unsigned char type, unsigned int declared)
{
	p[0] = type;
	p[1] = 0;
	put16(p, 2, declared);
}

// Validates a packet made of 'chunk' (body bytes only, in an exact size allocation) with the production validator
static int validates(const unsigned char *body, size_t bodyLen)
{
	int len;
	unsigned char *packet = sctp_packet(body, bodyLen, &len);
	unsigned char *exact = exact_copy(packet, (size_t)len);
	int r = ILibNativeTest_SctpValidate((const char*)exact, len);
	free(packet);
	free(exact);
	return r;
}

// One chunk of 'declared' length on the wire, backed by exactly 'actual' bytes (the rest of 'chunk' is zero)
static int validates_chunk(unsigned char type, unsigned int declared, size_t actual, const unsigned char *fields, size_t fieldsLen)
{
	unsigned char *chunk = (unsigned char*)calloc(actual == 0 ? 1 : actual, 1);
	int r;
	if (chunk == NULL) { abort(); }
	if (actual >= 4) { chunk_header(chunk, type, declared); }
	if (fields != NULL && fieldsLen > 0 && actual >= 4 + fieldsLen) { memcpy(chunk + 4, fields, fieldsLen); }
	r = validates(chunk, actual);
	free(chunk);
	return r;
}

TEST(test_sctp_common_chunk_lengths)
{
	unsigned char hb[8] = { 0 };
	unsigned int declared;

	// A chunk shorter than its 4 byte header is never valid
	for (declared = 0; declared <= 3; ++declared)
	{
		chunk_header(hb, 4, declared);
		CHECK_INT(validates(hb, 8), 0);
	}
	// Declared beyond the packet
	chunk_header(hb, 4, 9);
	CHECK_INT(validates(hb, 8), 0);
	chunk_header(hb, 4, 0xFFFF);
	CHECK_INT(validates(hb, 8), 0);
	// Minimum and padded forms
	chunk_header(hb, 4, 4);
	CHECK_INT(validates(hb, 4), 1);
	CHECK_INT(validates(hb, 8), 0);		// The 4 bytes after the chunk are a second chunk, whose length is 0
	chunk_header(hb, 4, 8);
	CHECK_INT(validates(hb, 8), 1);
	chunk_header(hb, 4, 5);
	CHECK_INT(validates(hb, 8), 1);
	CHECK_INT(validates(hb, 5), 1);		// The final chunk may omit its padding
	// Fewer than 4 bytes after the last chunk are padding
	chunk_header(hb, 4, 4);
	CHECK_INT(validates(hb, 6), 1);
	// No chunks at all
	CHECK_INT(validates(hb, 0), 1);
	// A short common header
	{
		unsigned char *tiny = exact_copy((const unsigned char*)"12345678901", 11);
		CHECK_INT(ILibNativeTest_SctpValidate((const char*)tiny, 11), 0);
		free(tiny);
	}
	// A valid chunk followed by a malformed one is rejected as a whole
	{
		unsigned char two[16] = { 0 };
		chunk_header(two, 4, 8);
		chunk_header(two + 8, 4, 2);
		CHECK_INT(validates(two, 16), 0);
		chunk_header(two + 8, 4, 8);
		CHECK_INT(validates(two, 16), 1);
	}
}

// INIT and INIT-ACK share the same layout. 'fixed' is the 20 byte chunk, 'params' the optional parameters.
static int validates_init(unsigned char type, unsigned int declared, const unsigned char *params, size_t paramsLen, size_t actual)
{
	unsigned char *chunk = (unsigned char*)calloc(actual == 0 ? 1 : actual, 1);
	int r;
	if (chunk == NULL) { abort(); }
	chunk_header(chunk, type, declared);
	if (actual > 20 && params != NULL) { memcpy(chunk + 20, params, paramsLen < actual - 20 ? paramsLen : actual - 20); }
	r = validates(chunk, actual);
	free(chunk);
	return r;
}

TEST(test_sctp_init_parameters)
{
	unsigned char p[16];
	unsigned char type;

	for (type = 1; type <= 2; ++type)
	{
		// Missing fixed bytes
		CHECK_INT(validates_init(type, 19, NULL, 0, 19), 0);
		CHECK_INT(validates_init(type, 4, NULL, 0, 4), 0);
		CHECK_INT(validates_init(type, 20, NULL, 0, 20), 1);

		// Parameter length 0, 1, 3 (below the 4 byte header) must be rejected rather than loop
		memset(p, 0, sizeof(p));
		put16(p, 0, 0x8008);
		put16(p, 2, 0);
		CHECK_INT(validates_init(type, 28, p, 8, 28), 0);
		put16(p, 2, 1);
		CHECK_INT(validates_init(type, 28, p, 8, 28), 0);
		put16(p, 2, 3);
		CHECK_INT(validates_init(type, 28, p, 8, 28), 0);
		// Parameter beyond the chunk
		put16(p, 2, 9);
		CHECK_INT(validates_init(type, 28, p, 8, 28), 0);
		put16(p, 2, 0xFFFF);
		CHECK_INT(validates_init(type, 28, p, 8, 28), 0);
		// Fewer than 4 bytes left for a parameter header
		CHECK_INT(validates_init(type, 22, p, 2, 22), 0);
		// Minimum parameter, exactly filling the chunk
		put16(p, 2, 4);
		CHECK_INT(validates_init(type, 24, p, 4, 24), 1);
		// Padded parameter: 5 bytes + 3 padding
		put16(p, 2, 5);
		CHECK_INT(validates_init(type, 28, p, 8, 28), 1);
		// Final parameter without padding
		CHECK_INT(validates_init(type, 25, p, 5, 25), 1);
		// Two parameters, the second one malformed
		memset(p, 0, sizeof(p));
		put16(p, 2, 4);
		put16(p, 6, 0);
		CHECK_INT(validates_init(type, 28, p, 8, 28), 0);
		put16(p, 6, 4);
		CHECK_INT(validates_init(type, 28, p, 8, 28), 1);
	}
}

TEST(test_sctp_sack_extents)
{
	unsigned char f[40];

	// Header only (12 bytes of chunk): the TSN, gap and duplicate counts are not all present
	CHECK_INT(validates_chunk(3, 12, 12, NULL, 0), 0);
	CHECK_INT(validates_chunk(3, 15, 15, NULL, 0), 0);
	// Minimum valid SACK
	memset(f, 0, sizeof(f));
	CHECK_INT(validates_chunk(3, 16, 16, f, 12), 1);
	// A gap count that does not fit
	put16(f, 8, 1);
	CHECK_INT(validates_chunk(3, 16, 16, f, 12), 0);
	put16(f, 8, 0xFFFF);
	CHECK_INT(validates_chunk(3, 16, 16, f, 12), 0);
	// A duplicate count that does not fit
	put16(f, 8, 0);
	put16(f, 10, 1);
	CHECK_INT(validates_chunk(3, 16, 16, f, 12), 0);
	// One gap block and one duplicate TSN
	memset(f, 0, sizeof(f));
	put16(f, 8, 1);
	put16(f, 10, 1);
	put16(f, 12, 2);	// Gap start
	put16(f, 14, 3);	// Gap end
	CHECK_INT(validates_chunk(3, 24, 24, f, 20), 1);
	// The gap count is satisfied, but the duplicate TSN is not
	CHECK_INT(validates_chunk(3, 20, 20, f, 16), 0);
	// Gap start after gap end
	put16(f, 12, 5);
	put16(f, 14, 4);
	CHECK_INT(validates_chunk(3, 24, 24, f, 20), 0);
	// Gap and duplicate counts that only fit when the gap bytes are not subtracted
	memset(f, 0, sizeof(f));
	put16(f, 8, 2);
	put16(f, 10, 1);
	put16(f, 12, 1); put16(f, 14, 1); put16(f, 16, 1); put16(f, 18, 1);
	CHECK_INT(validates_chunk(3, 24, 24, f, 20), 0);
	CHECK_INT(validates_chunk(3, 28, 28, f, 24), 1);
}

TEST(test_sctp_data_cookie_forwardtsn_extents)
{
	unsigned char f[16];
	unsigned int len;
	memset(f, 0, sizeof(f));

	// DATA needs its 16 byte header
	CHECK_INT(validates_chunk(0, 15, 15, NULL, 0), 0);
	CHECK_INT(validates_chunk(0, 4, 4, NULL, 0), 0);
	CHECK_INT(validates_chunk(0, 16, 16, NULL, 0), 1);
	CHECK_INT(validates_chunk(0, 20, 20, NULL, 0), 1);

	// COOKIE-ECHO needs its 8 byte timestamp
	CHECK_INT(validates_chunk(10, 11, 11, NULL, 0), 0);
	CHECK_INT(validates_chunk(10, 4, 4, NULL, 0), 0);
	CHECK_INT(validates_chunk(10, 12, 12, NULL, 0), 1);

	// FORWARD-TSN needs a TSN and whole 4 byte stream entries
	for (len = 4; len <= 7; ++len) { CHECK_INT(validates_chunk(192, len, len, NULL, 0), 0); }
	CHECK_INT(validates_chunk(192, 8, 8, NULL, 0), 1);
	CHECK_INT(validates_chunk(192, 9, 9, NULL, 0), 0);
	CHECK_INT(validates_chunk(192, 10, 10, NULL, 0), 0);
	CHECK_INT(validates_chunk(192, 11, 11, NULL, 0), 0);
	CHECK_INT(validates_chunk(192, 12, 12, NULL, 0), 1);
	CHECK_INT(validates_chunk(192, 16, 16, NULL, 0), 1);
}

TEST(test_sctp_abort_causes)
{
	unsigned char f[16];
	memset(f, 0, sizeof(f));

	// An ABORT without causes
	CHECK_INT(validates_chunk(6, 4, 4, NULL, 0), 1);
	// Cause length 0, 1, 3 must be rejected rather than loop
	put16(f, 0, 13); put16(f, 2, 0);
	CHECK_INT(validates_chunk(6, 12, 12, f, 4), 0);
	put16(f, 2, 1);
	CHECK_INT(validates_chunk(6, 12, 12, f, 4), 0);
	put16(f, 2, 3);
	CHECK_INT(validates_chunk(6, 12, 12, f, 4), 0);
	// Cause beyond the chunk
	put16(f, 2, 9);
	CHECK_INT(validates_chunk(6, 12, 12, f, 4), 0);
	put16(f, 2, 0xFFFF);
	CHECK_INT(validates_chunk(6, 12, 12, f, 4), 0);
	// Fewer than 4 bytes for a cause header
	CHECK_INT(validates_chunk(6, 6, 6, f, 2), 0);
	// Minimum cause, padded cause, final cause without padding
	put16(f, 2, 4);
	CHECK_INT(validates_chunk(6, 8, 8, f, 4), 1);
	put16(f, 2, 5);
	CHECK_INT(validates_chunk(6, 12, 12, f, 8), 1);
	CHECK_INT(validates_chunk(6, 9, 9, f, 5), 1);
	// A second cause that is malformed
	memset(f, 0, sizeof(f));
	put16(f, 2, 4);
	put16(f, 6, 2);
	CHECK_INT(validates_chunk(6, 12, 12, f, 8), 0);
	put16(f, 6, 4);
	CHECK_INT(validates_chunk(6, 12, 12, f, 8), 1);
}

// A RECONFIG chunk with one parameter of 'type' and 'plen' on the wire, backed by 'actualParam' bytes of parameter
static int validates_reconfig(unsigned int type, unsigned int plen, size_t actualParam, unsigned int chunkLen)
{
	unsigned char *chunk = (unsigned char*)calloc(4 + actualParam, 1);
	int r;
	if (chunk == NULL) { abort(); }
	chunk_header(chunk, 0x82, chunkLen);
	if (actualParam >= 4) { put16(chunk, 4, type); put16(chunk, 6, plen); }
	r = validates(chunk, 4 + actualParam);
	free(chunk);
	return r;
}

TEST(test_sctp_reconfig_extents)
{
	// Outgoing SSN reset (13) needs 16 bytes and whole 2 byte stream ids
	CHECK_INT(validates_reconfig(13, 4, 4, 8), 0);
	CHECK_INT(validates_reconfig(13, 15, 16, 20), 0);
	CHECK_INT(validates_reconfig(13, 16, 16, 20), 1);
	CHECK_INT(validates_reconfig(13, 17, 20, 21), 0);
	CHECK_INT(validates_reconfig(13, 18, 20, 22), 1);
	// Incoming SSN reset (14) needs 8 bytes and whole 2 byte stream ids
	CHECK_INT(validates_reconfig(14, 4, 4, 8), 0);
	CHECK_INT(validates_reconfig(14, 7, 8, 12), 0);
	CHECK_INT(validates_reconfig(14, 8, 8, 12), 1);
	CHECK_INT(validates_reconfig(14, 9, 12, 13), 0);
	CHECK_INT(validates_reconfig(14, 10, 12, 14), 1);
	// Response (16) needs sequence and result
	CHECK_INT(validates_reconfig(16, 4, 4, 8), 0);
	CHECK_INT(validates_reconfig(16, 11, 12, 16), 0);
	CHECK_INT(validates_reconfig(16, 12, 12, 16), 1);
	// Zero length, and a parameter that runs beyond its chunk
	CHECK_INT(validates_reconfig(13, 0, 16, 20), 0);
	CHECK_INT(validates_reconfig(14, 0, 8, 12), 0);
	CHECK_INT(validates_reconfig(13, 20, 16, 20), 0);
	CHECK_INT(validates_reconfig(14, 12, 8, 12), 0);
	CHECK_INT(validates_reconfig(16, 0xFFFF, 12, 16), 0);
	// A parameter that fits its chunk, but the chunk is longer than the packet
	CHECK_INT(validates_reconfig(14, 8, 8, 16), 0);
	// Unknown parameter types only need a sound header
	CHECK_INT(validates_reconfig(0x7F, 4, 4, 8), 1);
	CHECK_INT(validates_reconfig(0x7F, 3, 4, 8), 0);
	// Two parameters: a valid response, then a short outgoing reset
	{
		unsigned char two[4 + 12 + 8] = { 0 };
		chunk_header(two, 0x82, sizeof(two));
		put16(two, 4, 16); put16(two, 6, 12);
		put16(two, 16, 13); put16(two, 18, 8);
		CHECK_INT(validates(two, sizeof(two)), 0);
		put16(two, 18, 16);
		CHECK_INT(validates(two, sizeof(two)), 0);	// Beyond the chunk
	}
}

// Packet with one INIT chunk (non zero initiate tag), then 'tail' chunk bytes
static unsigned char* init_then(const unsigned char *tail, size_t tailLen, int *packetLen)
{
	unsigned char *body = (unsigned char*)calloc(20 + tailLen, 1);
	unsigned char *packet;
	if (body == NULL) { abort(); }
	chunk_header(body, 1, 20);
	put32(body, 4, 0x01020304);		// Initiate tag
	put32(body, 8, 65536);			// a_rwnd
	put16(body, 12, 16);			// Outbound streams
	put16(body, 14, 16);			// Inbound streams
	put32(body, 16, 100);			// Initial TSN
	if (tailLen > 0) { memcpy(body + 20, tail, tailLen); }
	packet = sctp_packet(body, 20 + tailLen, packetLen);
	free(body);
	return packet;
}

TEST(test_sctp_process_rejects_before_mutating_state)
{
	void *fx = ILibNativeTest_SctpFixtureCreate();
	unsigned char bad[4];
	unsigned char *packet;
	unsigned char *exact;
	int len;

	// A valid INIT alone is processed
	packet = init_then(NULL, 0, &len);
	exact = exact_copy(packet, (size_t)len);
	ILibNativeTest_SctpProcess(fx, (char*)exact, len);
	CHECK(ILibNativeTest_SctpGet(fx, "tag") != 0);
	CHECK_INT(ILibNativeTest_SctpGet(fx, "maxOutStreams"), 16);
	CHECK(ILibNativeTest_SctpSentLength() > 12);
	free(packet);
	free(exact);
	ILibNativeTest_SctpFixtureDestroy(fx);

	// The same INIT followed by a malformed chunk must not be half-processed
	fx = ILibNativeTest_SctpFixtureCreate();
	chunk_header(bad, 4, 2);
	packet = init_then(bad, 4, &len);
	exact = exact_copy(packet, (size_t)len);
	ILibNativeTest_SctpProcess(fx, (char*)exact, len);
	CHECK_INT(ILibNativeTest_SctpGet(fx, "tag"), 0);
	CHECK_INT(ILibNativeTest_SctpGet(fx, "maxOutStreams"), 0);
	CHECK_INT(ILibNativeTest_SctpSentLength(), 0);
	free(packet);
	free(exact);
	ILibNativeTest_SctpFixtureDestroy(fx);
}

TEST(test_sctp_process_init_parameter_zero_length_returns)
{
	void *fx = ILibNativeTest_SctpFixtureCreate();
	unsigned char param[4] = { 0x80, 0x08, 0x00, 0x00 };	// Parameter length 0
	unsigned char *packet;
	unsigned char *exact;
	unsigned char *body;
	int len;

	body = (unsigned char*)calloc(24, 1);
	if (body == NULL) { abort(); }
	chunk_header(body, 1, 24);
	put32(body, 4, 0x01020304);
	put32(body, 16, 100);
	memcpy(body + 20, param, 4);
	packet = sctp_packet(body, 24, &len);
	exact = exact_copy(packet, (size_t)len);
	ILibNativeTest_SctpProcess(fx, (char*)exact, len);		// Previously this never advanced
	CHECK_INT(ILibNativeTest_SctpGet(fx, "tag"), 0);
	CHECK_INT(ILibNativeTest_SctpSentLength(), 0);
	free(body);
	free(packet);
	free(exact);
	ILibNativeTest_SctpFixtureDestroy(fx);
}

// An INIT-ACK whose only parameter is a state cookie of 'cookieParamLen' bytes (including its 4 byte header)
static void process_initack_with_cookie(unsigned int cookieParamLen, int *sent)
{
	void *fx = ILibNativeTest_SctpFixtureCreate();
	size_t chunkLen = 20 + cookieParamLen;
	size_t padded = chunkLen + ((4 - (chunkLen % 4)) % 4);
	unsigned char *body = (unsigned char*)calloc(padded, 1);
	unsigned char *packet;
	unsigned char *exact;
	int len;
	if (body == NULL) { abort(); }
	chunk_header(body, 2, (unsigned int)chunkLen);
	put32(body, 4, 0x01020304);
	put32(body, 16, 100);
	put16(body, 20, 7);					// State cookie
	put16(body, 22, cookieParamLen);
	memset(body + 24, 0xC5, cookieParamLen - 4);
	packet = sctp_packet(body, padded, &len);
	exact = exact_copy(packet, (size_t)len);
	ILibNativeTest_SctpProcess(fx, (char*)exact, len);
	*sent = ILibNativeTest_SctpSentLength();
	if (*sent > 12) { CHECK_INT((unsigned char)ILibNativeTest_SctpSentBytes()[12], 10); }		// COOKIE-ECHO
	free(body);
	free(packet);
	free(exact);
	ILibNativeTest_SctpFixtureDestroy(fx);
}

TEST(test_sctp_initack_cookie_echo_capacity)
{
	int sent;
	process_initack_with_cookie(12, &sent);			// The cookie this stack generates
	CHECK(sent > 12);
	process_initack_with_cookie(4080, &sent);		// Exactly fills the 4096 byte response
	CHECK_INT(sent, 4096);
	process_initack_with_cookie(4084, &sent);		// One word too many: rejected, nothing is written
	CHECK_INT(sent, 0);
	process_initack_with_cookie(20000, &sent);
	CHECK_INT(sent, 0);
}

TEST(test_sctp_process_sack_data_cookie_forwardtsn)
{
	void *fx = ILibNativeTest_SctpFixtureCreate();
	unsigned char chunk[24];
	unsigned char *packet;
	unsigned char *exact;
	int len;

	// SACK with only part of its header is rejected without reading past the packet
	memset(chunk, 0, sizeof(chunk));
	chunk_header(chunk, 3, 12);
	packet = sctp_packet(chunk, 12, &len);
	exact = exact_copy(packet, (size_t)len);
	ILibNativeTest_SctpProcess(fx, (char*)exact, len);
	CHECK_INT(ILibNativeTest_SctpSentLength(), 0);
	free(packet);
	free(exact);

	// A minimum SACK is accepted
	memset(chunk, 0, sizeof(chunk));
	chunk_header(chunk, 3, 16);
	put32(chunk, 4, 0);
	put32(chunk, 8, 65536);
	packet = sctp_packet(chunk, 16, &len);
	exact = exact_copy(packet, (size_t)len);
	ILibNativeTest_SctpProcess(fx, (char*)exact, len);
	CHECK(ILibNativeTest_SctpGet(fx, "state") == 1);
	free(packet);
	free(exact);

	// A SACK claiming many gap blocks is rejected
	memset(chunk, 0, sizeof(chunk));
	chunk_header(chunk, 3, 16);
	put16(chunk, 12, 0xFFFF);
	packet = sctp_packet(chunk, 16, &len);
	exact = exact_copy(packet, (size_t)len);
	ILibNativeTest_SctpProcess(fx, (char*)exact, len);
	free(packet);
	free(exact);

	// Undersized DATA is rejected, and nothing is acknowledged
	memset(chunk, 0, sizeof(chunk));
	chunk_header(chunk, 0, 15);
	packet = sctp_packet(chunk, 15, &len);
	exact = exact_copy(packet, (size_t)len);
	ILibNativeTest_SctpProcess(fx, (char*)exact, len);
	CHECK_INT(ILibNativeTest_SctpGet(fx, "intsn"), 0);
	CHECK_INT(ILibNativeTest_SctpSentLength(), 0);
	free(packet);
	free(exact);

	// Minimum DATA (empty payload) with the next expected TSN is accepted and acknowledged
	memset(chunk, 0, sizeof(chunk));
	chunk_header(chunk, 0, 20);
	chunk[1] = 0x03;
	put32(chunk, 4, 1);				// TSN
	put32(chunk, 12, 51);			// Payload protocol: string
	packet = sctp_packet(chunk, 20, &len);
	exact = exact_copy(packet, (size_t)len);
	ILibNativeTest_SctpProcess(fx, (char*)exact, len);
	CHECK_INT(ILibNativeTest_SctpGet(fx, "intsn"), 1);
	CHECK(ILibNativeTest_SctpSentLength() > 12);
	free(packet);
	free(exact);

	// Undersized COOKIE-ECHO is rejected
	memset(chunk, 0, sizeof(chunk));
	chunk_header(chunk, 10, 8);
	packet = sctp_packet(chunk, 8, &len);
	exact = exact_copy(packet, (size_t)len);
	ILibNativeTest_SctpProcess(fx, (char*)exact, len);
	CHECK_INT(ILibNativeTest_SctpSentLength(), 0);
	free(packet);
	free(exact);

	// COOKIE-ECHO with its timestamp is acknowledged with COOKIE-ACK
	memset(chunk, 0, sizeof(chunk));
	chunk_header(chunk, 10, 12);
	packet = sctp_packet(chunk, 12, &len);
	exact = exact_copy(packet, (size_t)len);
	ILibNativeTest_SctpProcess(fx, (char*)exact, len);
	CHECK(ILibNativeTest_SctpSentLength() > 12);
	CHECK_INT((unsigned char)ILibNativeTest_SctpSentBytes()[12], 11);
	free(packet);
	free(exact);

	// FORWARD-TSN without its TSN, and with half an entry, are rejected
	memset(chunk, 0, sizeof(chunk));
	chunk_header(chunk, 192, 7);
	put32(chunk, 4, 50);
	packet = sctp_packet(chunk, 7, &len);
	exact = exact_copy(packet, (size_t)len);
	ILibNativeTest_SctpProcess(fx, (char*)exact, len);
	CHECK_INT(ILibNativeTest_SctpGet(fx, "intsn"), 1);
	free(packet);
	free(exact);
	chunk_header(chunk, 192, 10);
	packet = sctp_packet(chunk, 10, &len);
	exact = exact_copy(packet, (size_t)len);
	ILibNativeTest_SctpProcess(fx, (char*)exact, len);
	CHECK_INT(ILibNativeTest_SctpGet(fx, "intsn"), 1);
	free(packet);
	free(exact);

	// FORWARD-TSN with one stream entry advances the TSN
	memset(chunk, 0, sizeof(chunk));
	chunk_header(chunk, 192, 12);
	put32(chunk, 4, 50);
	put16(chunk, 8, 7);		// Stream
	put16(chunk, 10, 1);	// Stream sequence
	packet = sctp_packet(chunk, 12, &len);
	exact = exact_copy(packet, (size_t)len);
	ILibNativeTest_SctpProcess(fx, (char*)exact, len);
	CHECK_INT(ILibNativeTest_SctpGet(fx, "intsn"), 50);
	free(packet);
	free(exact);

	ILibNativeTest_SctpFixtureDestroy(fx);
}

// Delivers a RECONFIG chunk with one parameter to the real parser, and returns the number of response bytes
static int process_reconfig(unsigned int type, unsigned int plen, size_t actualParam)
{
	void *fx = ILibNativeTest_SctpFixtureCreate();
	size_t chunkLen = 4 + actualParam;
	size_t padded = chunkLen + ((4 - (chunkLen % 4)) % 4);
	unsigned char *body = (unsigned char*)calloc(padded, 1);
	unsigned char *packet;
	unsigned char *exact;
	int len, sent;
	if (body == NULL) { abort(); }
	chunk_header(body, 0x82, (unsigned int)chunkLen);
	put16(body, 4, type);
	put16(body, 6, plen);
	packet = sctp_packet(body, padded, &len);
	exact = exact_copy(packet, (size_t)len);
	ILibNativeTest_SctpProcess(fx, (char*)exact, len);
	sent = ILibNativeTest_SctpSentLength();
	free(body);
	free(packet);
	free(exact);
	ILibNativeTest_SctpFixtureDestroy(fx);
	return sent;
}

TEST(test_sctp_process_reconfig)
{
	// Malformed parameters are rejected without a response
	CHECK_INT(process_reconfig(13, 4, 4), 0);
	CHECK_INT(process_reconfig(13, 15, 16), 0);
	CHECK_INT(process_reconfig(14, 4, 4), 0);
	CHECK_INT(process_reconfig(14, 7, 8), 0);
	CHECK_INT(process_reconfig(16, 4, 4), 0);
	CHECK_INT(process_reconfig(16, 11, 12), 0);
	CHECK_INT(process_reconfig(14, 9, 12), 0);
	CHECK_INT(process_reconfig(14, 0, 8), 0);
	CHECK_INT(process_reconfig(14, 12, 8), 0);

	// An incoming reset of one stream is answered with an outgoing reset request
	CHECK(process_reconfig(14, 10, 12) >= 12 + 4 + 18);
	// An outgoing reset with one stream is answered with a response
	CHECK(process_reconfig(13, 18, 20) > 12);
	// A bare response needs no answer
	CHECK_INT(process_reconfig(16, 12, 12), 0);
}

TEST(test_sctp_process_reconfig_response_capacity)
{
	// 2000 streams would need ~4000 response bytes, which does not fit the 4096 byte buffer behind the header, the response and the pending request
	unsigned int plen = 8 + 2 * 2000;
	size_t chunkLen = 4 + plen;
	void *fx = ILibNativeTest_SctpFixtureCreate();
	unsigned char *body = (unsigned char*)calloc(chunkLen, 1);
	unsigned char *packet;
	unsigned char *exact;
	int len;
	if (body == NULL) { abort(); }
	chunk_header(body, 0x82, (unsigned int)chunkLen);
	put16(body, 4, 14);
	put16(body, 6, plen);
	packet = sctp_packet(body, chunkLen, &len);
	exact = exact_copy(packet, (size_t)len);
	ILibNativeTest_SctpProcess(fx, (char*)exact, len);
	CHECK_INT(ILibNativeTest_SctpSentLength(), 0);
	free(body);
	free(packet);
	free(exact);
	ILibNativeTest_SctpFixtureDestroy(fx);

	// 100 streams fit
	CHECK(process_reconfig(14, 8 + 200, 8 + 200) > 12 + 4 + 200);
}

// ---- DATA_CHANNEL_OPEN -------------------------------------------------------------------------------------------

// Builds a DATA_CHANNEL_OPEN message of exactly 12 + actualBody bytes. The wire label and protocol lengths may disagree with it.
static unsigned char* open_message(unsigned int labelLen, unsigned int protocolLen, const char *label, size_t actualBody, size_t *total)
{
	unsigned char *m = (unsigned char*)calloc(12 + actualBody, 1);
	if (m == NULL) { abort(); }
	m[0] = 0x03;
	put16(m, 8, labelLen);
	put16(m, 10, protocolLen);
	if (actualBody > 0 && label != NULL) { memcpy(m + 12, label, actualBody); }
	*total = 12 + actualBody;
	return m;
}

TEST(test_data_channel_open_bounds)
{
	void *fx = ILibNativeTest_SctpFixtureCreate();
	size_t total;
	unsigned char *m;
	unsigned char *snapshot;

	// An exact boundary label that has no NUL after it. The handler must hand out pointer and length, and never write to the message.
	m = open_message(5, 0, "hello", 5, &total);
	snapshot = exact_copy(m, total);
	ILibNativeTest_SctpStreamData(fx, 1, 50, (char*)m, (int)total);
	CHECK_INT(ILibNativeTest_OpenCallbackCount(), 1);
	CHECK_INT(ILibNativeTest_OpenCallbackLength(), 5);
	CHECK(ILibNativeTest_OpenCallbackLabel() == (const char*)m + 12);
	CHECK_BYTES(m, snapshot, total);
	free(m);
	free(snapshot);

	// A valid empty label
	m = open_message(0, 0, NULL, 0, &total);
	snapshot = exact_copy(m, total);
	ILibNativeTest_SctpStreamData(fx, 2, 50, (char*)m, (int)total);
	CHECK_INT(ILibNativeTest_OpenCallbackCount(), 1);
	CHECK_INT(ILibNativeTest_OpenCallbackLength(), 0);
	CHECK_BYTES(m, snapshot, total);
	free(m);
	free(snapshot);

	// A label and a protocol that both fit
	m = open_message(2, 3, "abXYZ", 5, &total);
	ILibNativeTest_SctpStreamData(fx, 3, 50, (char*)m, (int)total);
	CHECK_INT(ILibNativeTest_OpenCallbackCount(), 1);
	CHECK_INT(ILibNativeTest_OpenCallbackLength(), 2);
	free(m);

	// A label longer than the rest of the message
	m = open_message(10, 0, "hello", 5, &total);
	ILibNativeTest_SctpStreamData(fx, 4, 50, (char*)m, (int)total);
	CHECK_INT(ILibNativeTest_OpenCallbackCount(), 0);
	free(m);
	m = open_message(0xFFFF, 0, "hello", 5, &total);
	ILibNativeTest_SctpStreamData(fx, 4, 50, (char*)m, (int)total);
	CHECK_INT(ILibNativeTest_OpenCallbackCount(), 0);
	free(m);

	// A protocol longer than what is left after the label
	m = open_message(2, 100, "ab", 2, &total);
	ILibNativeTest_SctpStreamData(fx, 5, 50, (char*)m, (int)total);
	CHECK_INT(ILibNativeTest_OpenCallbackCount(), 0);
	free(m);
	m = open_message(2, 4, "abXYZ", 5, &total);	// One byte too many for the protocol
	ILibNativeTest_SctpStreamData(fx, 5, 50, (char*)m, (int)total);
	CHECK_INT(ILibNativeTest_OpenCallbackCount(), 0);
	free(m);
	m = open_message(0xFFFF, 0xFFFF, "ab", 2, &total);	// Their sum does not wrap into range
	ILibNativeTest_SctpStreamData(fx, 5, 50, (char*)m, (int)total);
	CHECK_INT(ILibNativeTest_OpenCallbackCount(), 0);
	free(m);

	// Messages that are shorter than the fixed header
	m = open_message(0, 0, NULL, 0, &total);
	ILibNativeTest_SctpStreamData(fx, 6, 50, (char*)m, 11);
	CHECK_INT(ILibNativeTest_OpenCallbackCount(), 0);
	ILibNativeTest_SctpStreamData(fx, 6, 50, (char*)m, 1);
	CHECK_INT(ILibNativeTest_OpenCallbackCount(), 0);
	ILibNativeTest_SctpStreamData(fx, 6, 50, (char*)m, 0);
	CHECK_INT(ILibNativeTest_OpenCallbackCount(), 0);
	free(m);

	ILibNativeTest_SctpFixtureDestroy(fx);
}

// ---- Close-all enumeration ---------------------------------------------------------------------------------------

static void check_collected_ids(int entries)
{
	unsigned short *ids = NULL;
	int count = ILibNativeTest_CollectChannelIds(entries, &ids);
	unsigned char *seen = (unsigned char*)calloc(2048, 1);
	int i;
	if (seen == NULL) { abort(); }
	CHECK_INT(count, entries);
	CHECK(ids != NULL);
	for (i = 0; i < count && ids != NULL; ++i)
	{
		if (ids[i] >= 2048 || seen[ids[i]] != 0) { CHECK(!"stream id out of range or collected twice"); }
		else { seen[ids[i]] = 1; }
	}
	for (i = 0; i < entries; ++i) { if (seen[i] != 1) { CHECK(!"stream id was dropped"); break; } }
	free(seen);
	free(ids);
}

TEST(test_close_all_enumeration_capacity)
{
	check_collected_ids(0);
	check_collected_ids(1);
	check_collected_ids(1023);
	check_collected_ids(1024);		// The maximum stream count: needs all 1024 slots
	check_collected_ids(1025);		// Corrupt state with more entries than the maximum
}

// ---- STUN slots --------------------------------------------------------------------------------------------------

// A 20 byte STUN binding success response whose transaction id starts with 'slot'
static void stun_response(unsigned char *packet, unsigned char slot)
{
	memset(packet, 0xAA, 20);
	put16(packet, 0, 0x0101);
	put16(packet, 2, 0);
	put32(packet, 4, 0x2112A442);
	packet[8] = slot;
}

TEST(test_stun_response_slots)
{
	void *fx = ILibNativeTest_StunCreate();
	unsigned char packet[20];
	unsigned char *exact;

	ILibNativeTest_StunSetIce(fx, 2, -1);				// A valid ICE slot with no DTLS session
	ILibNativeTest_StunSetIce(fx, 4, 7);				// Claims a DTLS session that does not exist
	ILibNativeTest_StunSetIce(fx, 5, 10);				// Claims a DTLS session beyond the array
	ILibNativeTest_StunSetIce(fx, 6, 1);				// Claims a DTLS session that exists
	ILibNativeTest_StunSetDtlsSession(fx, 1);

	// Slot 10 is one past the last slot, and slot 255 is far outside the arrays
	stun_response(packet, 10);
	exact = exact_copy(packet, 20);
	CHECK_INT(ILibNativeTest_StunProcess(fx, (char*)exact, 20), 1);
	free(exact);
	stun_response(packet, 255);
	exact = exact_copy(packet, 20);
	CHECK_INT(ILibNativeTest_StunProcess(fx, (char*)exact, 20), 1);
	free(exact);

	// A slot in range with no ICE state
	stun_response(packet, 3);
	exact = exact_copy(packet, 20);
	CHECK_INT(ILibNativeTest_StunProcess(fx, (char*)exact, 20), 1);
	free(exact);

	// An encoded DTLS slot that is out of range, and one in range with no session
	stun_response(packet, 0x8A);
	exact = exact_copy(packet, 20);
	CHECK_INT(ILibNativeTest_StunProcess(fx, (char*)exact, 20), 1);
	free(exact);
	stun_response(packet, 0x85);
	exact = exact_copy(packet, 20);
	CHECK_INT(ILibNativeTest_StunProcess(fx, (char*)exact, 20), 1);
	free(exact);

	// A stale DTLS index (empty, or beyond the array) does not reach the session arrays
	stun_response(packet, 4);
	exact = exact_copy(packet, 20);
	CHECK_INT(ILibNativeTest_StunProcess(fx, (char*)exact, 20), 1);
	CHECK_INT(ILibNativeTest_StunCandidateResponded(fx, 4), 0);
	free(exact);
	stun_response(packet, 5);
	exact = exact_copy(packet, 20);
	CHECK_INT(ILibNativeTest_StunProcess(fx, (char*)exact, 20), 1);
	CHECK_INT(ILibNativeTest_StunCandidateResponded(fx, 5), 0);
	free(exact);

	// An ICE slot that has a live DTLS session is handled without touching the candidate list
	stun_response(packet, 6);
	exact = exact_copy(packet, 20);
	CHECK_INT(ILibNativeTest_StunProcess(fx, (char*)exact, 20), 1);
	CHECK_INT(ILibNativeTest_StunCandidateResponded(fx, 6), 0);
	free(exact);

	// A valid slot reaches normal handling: the response from the host candidate is recorded
	stun_response(packet, 2);
	exact = exact_copy(packet, 20);
	CHECK_INT(ILibNativeTest_StunProcess(fx, (char*)exact, 20), 1);
	CHECK_INT(ILibNativeTest_StunCandidateResponded(fx, 2), 1);
	free(exact);

	ILibNativeTest_StunDestroy(fx);
}

// ---- TURN builders -----------------------------------------------------------------------------------------------

// Walks a built STUN packet and checks its framing. 'types' lists the expected attribute types in order.
// Returns the offset of attribute 'index' via 'offsets', or checks and returns nothing if 'offsets' is NULL.
static void check_stun_packet(const unsigned char *packet, int len, const unsigned int *types, int typeCount, size_t *offsets)
{
	size_t off = 20;
	int i;

	CHECK(len >= 20);
	if (len < 20) { return; }
	CHECK_INT(get16(packet, 0) & 0xC000, 0);
	CHECK_INT(((unsigned)packet[4] << 24 | (unsigned)packet[5] << 16 | (unsigned)packet[6] << 8 | packet[7]), 0x2112A442);
	CHECK_INT(get16(packet, 2), len - 20);				// The header length is the bytes emitted
	CHECK_INT((len - 20) % 4, 0);

	for (i = 0; i < typeCount; ++i)
	{
		unsigned int alen;
		size_t padded;
		size_t j;
		if (off + 4 > (size_t)len) { CHECK(!"attribute header beyond the packet"); return; }
		CHECK_INT(get16(packet, off), types[i]);
		alen = get16(packet, off + 2);
		padded = alen + ((4 - (alen % 4)) % 4);
		if (off + 4 + padded > (size_t)len) { CHECK(!"attribute beyond the packet"); return; }
		for (j = alen; j < padded; ++j) { CHECK_INT(packet[off + 4 + j], 0); }
		if (offsets != NULL) { offsets[i] = off; }
		off += 4 + padded;
	}
	CHECK_INT(off, len);									// The attributes account for every byte
}

static void fill(char *p, size_t n, char c) { memset(p, c, n); }

static void set_credentials(void *turn, int userLen, int passLen, int realmLen, int nonceLen)
{
	char *u = (char*)malloc((size_t)userLen), *p = (char*)malloc((size_t)passLen), *r = (char*)malloc((size_t)realmLen), *n = (char*)malloc((size_t)nonceLen);
	if (u == NULL || p == NULL || r == NULL || n == NULL) { abort(); }
	fill(u, (size_t)userLen, 'u'); fill(p, (size_t)passLen, 'p'); fill(r, (size_t)realmLen, 'r'); fill(n, (size_t)nonceLen, 'n');
	ILibNativeTest_TurnSetCredentials(turn, u, userLen, p, passLen, r, realmLen, n, nonceLen);
	free(u); free(p); free(r); free(n);
}

TEST(test_turn_integrity_key_incremental)
{
	// Credentials longer than the 128 bytes of the old staging buffer hash exactly as "username:realm:password" does
	void *turn = ILibNativeTest_TurnCreate();
	char key[16], expected[16];
	char *joined;
	size_t u = 100, p = 300, r = 700;

	set_credentials(turn, (int)u, (int)p, (int)r, 10);
	ILibNativeTest_TurnGenerateIntegrityKey(turn, key);
	joined = (char*)malloc(u + p + r + 3);
	if (joined == NULL) { abort(); }
	memset(joined, 'u', u); joined[u] = ':';
	memset(joined + u + 1, 'r', r); joined[u + 1 + r] = ':';
	memset(joined + u + r + 2, 'p', p);
	util_md5(joined, u + p + r + 2, expected);
	CHECK_BYTES(key, expected, 16);
	free(joined);
	ILibNativeTest_TurnDestroy(turn);

	// And short credentials, as before
	turn = ILibNativeTest_TurnCreate();
	ILibNativeTest_TurnSetCredentials(turn, "alice", 5, "secret", 6, "example.org", 11, "nonce", 5);
	ILibNativeTest_TurnGenerateIntegrityKey(turn, key);
	util_md5((char*)"alice:example.org:secret", 24, expected);
	CHECK_BYTES(key, expected, 16);
	ILibNativeTest_TurnDestroy(turn);
}

TEST(test_turn_refresh_builder)
{
	static const unsigned int types[] = { STUN_ATTRIB_USERNAME, STUN_ATTRIB_REALM, STUN_ATTRIB_NONCE, STUN_ATTRIB_MESSAGE_INTEGRITY, STUN_ATTRIB_FINGERPRINT };
	int userLens[] = { 1, 5, 6, 7, 8, 200 };
	size_t i;
	for (i = 0; i < sizeof(userLens) / sizeof(userLens[0]); ++i)
	{
		void *turn = ILibNativeTest_TurnCreate();
		int len = 0;
		unsigned char *packet;
		// Long realm and nonce that overflowed the old fixed 256 byte packet
		set_credentials(turn, userLens[i], 40, 300, 301);
		packet = (unsigned char*)ILibNativeTest_TurnBuildRefresh(turn, &len);
		CHECK(packet != NULL);
		if (packet != NULL)
		{
			unsigned char *exact = exact_copy(packet, (size_t)len);	// ASan sees the real extent
			size_t offsets[5];
			check_stun_packet(exact, len, types, 5, offsets);
			CHECK_INT(get16(exact, 0), 0x0004);
			CHECK_INT(get16(exact, offsets[1] + 2), 300);
			CHECK_INT(get16(exact, offsets[2] + 2), 301);
			CHECK_INT(get16(exact, offsets[3] + 2), 20);
			free(exact);
			free(packet);
		}
		ILibNativeTest_TurnDestroy(turn);
	}
}

TEST(test_turn_allocate_retry_builder)
{
	static const unsigned int types[] = { STUN_ATTRIB_REQUESTED_TRANSPORT, STUN_ATTRIB_NONCE, STUN_ATTRIB_REALM, STUN_ATTRIB_USERNAME, STUN_ATTRIB_MESSAGE_INTEGRITY, STUN_ATTRIB_FINGERPRINT };
	void *turn = ILibNativeTest_TurnCreate();
	char nonce[300], realm[301];
	int len = 0;
	unsigned char *packet;
	size_t offsets[6];

	fill(nonce, sizeof(nonce), 'n');
	fill(realm, sizeof(realm), 'r');
	ILibNativeTest_TurnSetCredentials(turn, "user", 4, "password", 8, realm, (int)sizeof(realm), nonce, (int)sizeof(nonce));
	packet = (unsigned char*)ILibNativeTest_TurnBuildAllocateRetry(turn, nonce, (int)sizeof(nonce), realm, (int)sizeof(realm), &len);
	CHECK(packet != NULL);
	if (packet != NULL)
	{
		unsigned char *exact = exact_copy(packet, (size_t)len);
		check_stun_packet(exact, len, types, 6, offsets);
		CHECK_INT(get16(exact, 0), 0x0003);
		CHECK_INT(get16(exact, offsets[1] + 2), 300);
		CHECK_INT(get16(exact, offsets[2] + 2), 301);
		CHECK_INT(exact[offsets[0] + 4], 17);	// UDP
		free(exact);
		free(packet);
	}

	// A nonce that cannot be encoded is rejected
	CHECK(ILibNativeTest_TurnBuildAllocateRetry(turn, nonce, 70000, realm, (int)sizeof(realm), &len) == NULL);
	CHECK(ILibNativeTest_TurnBuildAllocateRetry(turn, nonce, -1, realm, (int)sizeof(realm), &len) == NULL);
	ILibNativeTest_TurnDestroy(turn);
}

static void make_ipv4(struct sockaddr_in6 *a, const char *text, unsigned short port)
{
	struct sockaddr_in *a4 = (struct sockaddr_in*)a;
	memset(a, 0, sizeof(*a));
	a4->sin_family = AF_INET;
	a4->sin_port = htons(port);
	inet_pton(AF_INET, text, &a4->sin_addr);
}
static void make_ipv6(struct sockaddr_in6 *a, const char *text, unsigned short port)
{
	memset(a, 0, sizeof(*a));
	a->sin6_family = AF_INET6;
	a->sin6_port = htons(port);
	inet_pton(AF_INET6, text, &a->sin6_addr);
}

TEST(test_turn_create_permission_builder)
{
	void *turn = ILibNativeTest_TurnCreate();
	struct sockaddr_in6 perms[5];
	unsigned int types[5 + 5];
	size_t offsets[5 + 5];
	int len = 0, i, n;
	unsigned char *packet;

	set_credentials(turn, 12, 20, 280, 290);
	for (n = 0; n <= 5; ++n)
	{
		for (i = 0; i < n; ++i)
		{
			if (i % 2 == 0) { make_ipv4(&perms[i], "192.0.2.17", (unsigned short)(1000 + i)); }
			else { make_ipv6(&perms[i], "2001:db8::17", (unsigned short)(1000 + i)); }
		}
		for (i = 0; i < n; ++i) { types[i] = STUN_ATTRIB_XOR_PEER_ADDRESS; }
		types[n] = STUN_ATTRIB_USERNAME; types[n + 1] = STUN_ATTRIB_REALM; types[n + 2] = STUN_ATTRIB_NONCE;
		types[n + 3] = STUN_ATTRIB_MESSAGE_INTEGRITY; types[n + 4] = STUN_ATTRIB_FINGERPRINT;

		packet = (unsigned char*)ILibNativeTest_TurnBuildCreatePermission(turn, perms, n, &len);
		CHECK(packet != NULL);
		if (packet == NULL) { continue; }
		{
			unsigned char *exact = exact_copy(packet, (size_t)len);
			check_stun_packet(exact, len, types, n + 5, offsets);
			CHECK_INT(get16(exact, 0), 0x0008);
			for (i = 0; i < n; ++i) { CHECK_INT(get16(exact, offsets[i] + 2), i % 2 == 0 ? 8 : 20); }
			free(exact);
		}
		free(packet);
	}

	// Rejected inputs
	CHECK(ILibNativeTest_TurnBuildCreatePermission(turn, perms, -1, &len) == NULL);
	CHECK(ILibNativeTest_TurnBuildCreatePermission(turn, NULL, 1, &len) == NULL);
	ILibNativeTest_TurnDestroy(turn);

	// So many IPv6 permissions that the STUN body would exceed 65535 bytes
	{
		int many = 3000;
		struct sockaddr_in6 *list = (struct sockaddr_in6*)malloc((size_t)many * sizeof(*list));
		if (list == NULL) { abort(); }
		turn = ILibNativeTest_TurnCreate();
		set_credentials(turn, 12, 20, 20, 20);
		for (i = 0; i < many; ++i) { make_ipv6(&list[i], "2001:db8::17", 1000); }
		CHECK(ILibNativeTest_TurnBuildCreatePermission(turn, list, many, &len) == NULL);
		many = 2000;		// 2000 * 24 bytes still fits
		packet = (unsigned char*)ILibNativeTest_TurnBuildCreatePermission(turn, list, many, &len);
		CHECK(packet != NULL);
		if (packet != NULL) { unsigned char *exact = exact_copy(packet, (size_t)len); CHECK_INT(get16(exact, 2), len - 20); free(exact); free(packet); }
		ILibNativeTest_TurnDestroy(turn);
		free(list);
	}
}

TEST(test_turn_send_indication_builder)
{
	static const unsigned int types[] = { STUN_ATTRIB_XOR_PEER_ADDRESS, STUN_ATTRIB_DATA, STUN_ATTRIB_FINGERPRINT };
	int family, length;
	for (family = 0; family < 2; ++family)
	{
		for (length = 0; length <= 9; ++length)		// All four alignment residues, twice
		{
			struct sockaddr_in6 peer;
			char data[9];
			int len = 0;
			unsigned char *packet;
			size_t padded = (size_t)length + ((4 - (length % 4)) % 4);
			size_t addr = family == 0 ? 8 : 20;
			size_t offsets[3];

			memset(data, 0x5A, sizeof(data));
			if (family == 0) { make_ipv4(&peer, "198.51.100.9", 4000); } else { make_ipv6(&peer, "2001:db8::9", 4000); }
			packet = (unsigned char*)ILibNativeTest_TurnBuildSendIndication(&peer, data, length, &len);
			CHECK(packet != NULL);
			if (packet == NULL) { continue; }
			CHECK_INT(len, 20 + (4 + addr) + (4 + padded) + 8);
			{
				unsigned char *exact = exact_copy(packet, (size_t)len);
				check_stun_packet(exact, len, types, 3, offsets);
				CHECK_INT(get16(exact, 0), 0x0016);
				CHECK_INT(get16(exact, offsets[0] + 2), addr);
				CHECK_INT(get16(exact, offsets[1] + 2), length);
				if (length > 0) { CHECK_BYTES(exact + offsets[1] + 4, data, (size_t)length); }
				free(exact);
			}
			free(packet);
		}
	}

	// Rejected: a negative length, and a value that cannot be encoded
	{
		struct sockaddr_in6 peer;
		int len = 0;
		char *big = (char*)malloc(70000);
		if (big == NULL) { abort(); }
		memset(big, 0, 70000);
		make_ipv4(&peer, "198.51.100.9", 4000);
		CHECK(ILibNativeTest_TurnBuildSendIndication(&peer, big, -1, &len) == NULL);
		CHECK(ILibNativeTest_TurnBuildSendIndication(&peer, big, 70000, &len) == NULL);
		CHECK(ILibNativeTest_TurnBuildSendIndication(&peer, big, 65535 - 20, &len) == NULL);
		{
			// The largest payload that keeps the body at 65532 bytes: address(12) + DATA header(4) + fingerprint(8) + data
			unsigned char *packet = (unsigned char*)ILibNativeTest_TurnBuildSendIndication(&peer, big, 65532 - 24, &len);
			CHECK(packet != NULL);
			if (packet != NULL) { CHECK_INT(len, 20 + 65532); free(packet); }
		}
		CHECK(ILibNativeTest_TurnBuildSendIndication(&peer, big, 65532 - 24 + 1, &len) == NULL);
		free(big);
	}
}

TEST(test_turn_channel_binding_builder)
{
	static const unsigned int types[] = { STUN_ATTRIB_XOR_PEER_ADDRESS, TURN_CHANNEL_NUMBER, STUN_ATTRIB_USERNAME, STUN_ATTRIB_REALM, STUN_ATTRIB_NONCE, STUN_ATTRIB_MESSAGE_INTEGRITY, STUN_ATTRIB_FINGERPRINT };
	int family;
	for (family = 0; family < 2; ++family)
	{
		void *turn = ILibNativeTest_TurnCreate();
		struct sockaddr_in6 peer;
		int len = 0;
		unsigned char *packet;
		size_t offsets[7];

		set_credentials(turn, 33, 20, 290, 291);
		if (family == 0) { make_ipv4(&peer, "203.0.113.4", 5000); } else { make_ipv6(&peer, "2001:db8::4", 5000); }
		packet = (unsigned char*)ILibNativeTest_TurnBuildChannelBinding(turn, 3, &peer, &len);
		CHECK(packet != NULL);
		if (packet != NULL)
		{
			unsigned char *exact = exact_copy(packet, (size_t)len);
			check_stun_packet(exact, len, types, 7, offsets);
			CHECK_INT(get16(exact, 0), 0x0009);
			CHECK_INT(get16(exact, offsets[0] + 2), family == 0 ? 8 : 20);
			CHECK_INT(get16(exact, offsets[1] + 4), 3 ^ 0x4000);
			free(exact);
			free(packet);
		}
		ILibNativeTest_TurnDestroy(turn);
	}
}

TEST(test_turn_builder_body_limit)
{
	// body = 12 + padded(user) + padded(realm) + padded(nonce) + 24 + 8. 65532 is the largest value that is a multiple of 4 and fits 16 bits.
	void *turn = ILibNativeTest_TurnCreate();
	int len = 0;
	unsigned char *packet;

	set_credentials(turn, 100, 8, 100, 65288);
	packet = (unsigned char*)ILibNativeTest_TurnBuildRefresh(turn, &len);
	CHECK(packet != NULL);
	if (packet != NULL) { CHECK_INT(len, 20 + 65532); CHECK_INT(get16(packet, 2), 65532); free(packet); }
	ILibNativeTest_TurnDestroy(turn);

	turn = ILibNativeTest_TurnCreate();
	set_credentials(turn, 100, 8, 100, 65292);			// Four bytes over
	CHECK(ILibNativeTest_TurnBuildRefresh(turn, &len) == NULL);
	ILibNativeTest_TurnDestroy(turn);

	turn = ILibNativeTest_TurnCreate();
	set_credentials(turn, 70000, 8, 10, 10);			// An attribute that cannot be expressed in 16 bits
	CHECK(ILibNativeTest_TurnBuildRefresh(turn, &len) == NULL);
	ILibNativeTest_TurnDestroy(turn);

	turn = ILibNativeTest_TurnCreate();
	set_credentials(turn, 30000, 8, 30000, 30000);		// Each fits, the sum does not
	CHECK(ILibNativeTest_TurnBuildRefresh(turn, &len) == NULL);
	ILibNativeTest_TurnDestroy(turn);
}

// ---- TURN stream framing -----------------------------------------------------------------------------------------

// A STUN data indication (type 0x0017) of 20 + body bytes. The body is zero attributes, so dispatch has nothing to deliver.
static unsigned char* stun_record(size_t body)
{
	unsigned char *r = (unsigned char*)calloc(20 + body, 1);
	if (r == NULL) { abort(); }
	put16(r, 0, 0x0017);
	put16(r, 2, (unsigned int)body);
	put32(r, 4, 0x2112A442);
	return r;
}

TEST(test_turn_stream_framing_stun)
{
	void *turn = ILibNativeTest_TurnCreate();
	unsigned char *rec = stun_record(0);
	unsigned char *exact;
	int begin;
	int remaining;

	// Incomplete headers wait for more data, and consume nothing
	{
		int partial[] = { 0, 3, 4, 7, 19 };
		size_t i;
		for (i = 0; i < sizeof(partial) / sizeof(partial[0]); ++i)
		{
			exact = exact_copy(rec, (size_t)partial[i]);
			begin = 0;
			ILibNativeTest_TurnOnData(turn, (char*)exact, &begin, partial[i]);
			CHECK_INT(begin, 0);
			CHECK_INT(ILibNativeTest_TurnStunDispatchCount, 0);
			free(exact);
		}
	}

	// A complete record is dispatched once and consumed
	exact = exact_copy(rec, 20);
	begin = 0;
	ILibNativeTest_TurnOnData(turn, (char*)exact, &begin, 20);
	CHECK_INT(begin, 20);
	CHECK_INT(ILibNativeTest_TurnStunDispatchCount, 1);
	free(exact);

	// A record behind a non zero begin offset: remaining is measured from it
	{
		unsigned char *stream = (unsigned char*)calloc(8 + 20, 1);
		if (stream == NULL) { abort(); }
		memcpy(stream + 8, rec, 20);
		begin = 8;
		ILibNativeTest_TurnOnData(turn, (char*)stream, &begin, 28);
		CHECK_INT(begin, 28);
		CHECK_INT(ILibNativeTest_TurnStunDispatchCount, 1);
		// Only 19 bytes remain after the offset, although endPointer (27) is larger than the record length
		begin = 8;
		{
			unsigned char *short_stream = exact_copy(stream, 27);
			ILibNativeTest_TurnOnData(turn, (char*)short_stream, &begin, 27);
			free(short_stream);
		}
		CHECK_INT(begin, 8);
		CHECK_INT(ILibNativeTest_TurnStunDispatchCount, 0);
		free(stream);
	}

	// A record whose declared length is beyond what has arrived is incomplete
	free(rec);
	rec = stun_record(8);
	remaining = 27;
	exact = exact_copy(rec, (size_t)remaining);
	begin = 0;
	ILibNativeTest_TurnOnData(turn, (char*)exact, &begin, remaining);
	CHECK_INT(begin, 0);
	CHECK_INT(ILibNativeTest_TurnStunDispatchCount, 0);
	free(exact);
	exact = exact_copy(rec, 28);
	begin = 0;
	ILibNativeTest_TurnOnData(turn, (char*)exact, &begin, 28);
	CHECK_INT(begin, 28);
	CHECK_INT(ILibNativeTest_TurnStunDispatchCount, 1);
	free(exact);
	free(rec);

	// The largest body must not wrap a 16 bit total length (20 + 65532 = 65552)
	rec = stun_record(65532);
	exact = exact_copy(rec, 65551);
	begin = 0;
	ILibNativeTest_TurnOnData(turn, (char*)exact, &begin, 65551);
	CHECK_INT(begin, 0);
	CHECK_INT(ILibNativeTest_TurnStunDispatchCount, 0);
	free(exact);
	exact = exact_copy(rec, 65552);
	begin = 0;
	ILibNativeTest_TurnOnData(turn, (char*)exact, &begin, 65552);
	CHECK_INT(begin, 65552);
	CHECK_INT(ILibNativeTest_TurnStunDispatchCount, 1);
	free(exact);
	free(rec);

	// Invalid magic cannot be framed: dropped without dispatch, and it must not stall the stream
	rec = stun_record(0);
	put32(rec, 4, 0xDEADBEEF);
	exact = exact_copy(rec, 20);
	begin = 0;
	ILibNativeTest_TurnOnData(turn, (char*)exact, &begin, 20);
	CHECK_INT(begin, 20);
	CHECK_INT(ILibNativeTest_TurnStunDispatchCount, 0);
	free(exact);
	free(rec);

	// A begin pointer outside of the buffer is a framing error
	rec = stun_record(0);
	exact = exact_copy(rec, 20);
	begin = 25;
	ILibNativeTest_TurnOnData(turn, (char*)exact, &begin, 20);
	CHECK_INT(begin, 20);
	CHECK_INT(ILibNativeTest_TurnStunDispatchCount, 0);
	begin = -1;
	ILibNativeTest_TurnOnData(turn, (char*)exact, &begin, 20);
	CHECK_INT(begin, 20);
	CHECK_INT(ILibNativeTest_TurnStunDispatchCount, 0);
	free(exact);
	free(rec);

	ILibNativeTest_TurnDestroy(turn);
}

TEST(test_turn_stream_framing_channel_data)
{
	void *turn = ILibNativeTest_TurnCreate();
	unsigned char frame[16];
	unsigned char *exact;
	int begin;

	memset(frame, 0x77, sizeof(frame));
	put16(frame, 0, 0x4001);
	put16(frame, 2, 5);			// 5 bytes of data, padded to 8: the frame is 12 bytes

	// Fewer than 4 bytes, or a body that has not fully arrived
	{
		int partial[] = { 0, 3, 4, 11 };
		size_t i;
		for (i = 0; i < sizeof(partial) / sizeof(partial[0]); ++i)
		{
			exact = exact_copy(frame, (size_t)partial[i]);
			begin = 0;
			ILibNativeTest_TurnOnData(turn, (char*)exact, &begin, partial[i]);
			CHECK_INT(begin, 0);
			CHECK_INT(ILibNativeTest_TurnChannelCount(), 0);
			free(exact);
		}
	}

	// A complete frame advances by its padded size
	exact = exact_copy(frame, 12);
	begin = 0;
	ILibNativeTest_TurnOnData(turn, (char*)exact, &begin, 12);
	CHECK_INT(begin, 12);
	CHECK_INT(ILibNativeTest_TurnChannelCount(), 1);
	CHECK_INT(ILibNativeTest_TurnChannelNumber(), 1);
	CHECK_INT(ILibNativeTest_TurnChannelOffset(), 4);
	CHECK_INT(ILibNativeTest_TurnChannelLength(), 5);
	free(exact);

	// Behind a begin offset
	{
		unsigned char *stream = (unsigned char*)calloc(8 + 12, 1);
		if (stream == NULL) { abort(); }
		memcpy(stream + 8, frame, 12);
		begin = 8;
		ILibNativeTest_TurnOnData(turn, (char*)stream, &begin, 20);
		CHECK_INT(begin, 20);
		CHECK_INT(ILibNativeTest_TurnChannelCount(), 1);
		CHECK_INT(ILibNativeTest_TurnChannelOffset(), 12);
		free(stream);
	}

	// A frame of length zero still consumes its header
	put16(frame, 2, 0);
	exact = exact_copy(frame, 4);
	begin = 0;
	ILibNativeTest_TurnOnData(turn, (char*)exact, &begin, 4);
	CHECK_INT(begin, 4);
	CHECK_INT(ILibNativeTest_TurnChannelCount(), 1);
	CHECK_INT(ILibNativeTest_TurnChannelLength(), 0);
	free(exact);

	// The maximum length body (65535, padded to 65536) is not truncated to 16 bits
	{
		unsigned char *big = (unsigned char*)calloc(4 + 65536, 1);
		if (big == NULL) { abort(); }
		put16(big, 0, 0x7FFF);
		put16(big, 2, 0xFFFF);
		begin = 0;
		ILibNativeTest_TurnOnData(turn, (char*)big, &begin, 4 + 65535);
		CHECK_INT(begin, 0);
		CHECK_INT(ILibNativeTest_TurnChannelCount(), 0);
		ILibNativeTest_TurnOnData(turn, (char*)big, &begin, 4 + 65536);
		CHECK_INT(begin, 4 + 65536);
		CHECK_INT(ILibNativeTest_TurnChannelNumber(), 0x3FFF);
		CHECK_INT(ILibNativeTest_TurnChannelLength(), 65535);
		free(big);
	}

	ILibNativeTest_TurnDestroy(turn);
}

TEST(test_turn_channel_slot_mapping)
{
	void *stun = ILibNativeTest_StunCreate();
	void *turn = ILibNativeTest_TurnCreate();
	unsigned char *junk = exact_copy((const unsigned char*)"x", 1);
	unsigned short channel;

	ILibNativeTest_StunSetDtlsSession(stun, 3);
	// Slot 3 has a session. Slot 5 does not. Slot 10 is past the array. Anything larger is far outside of it.
	for (channel = 0; channel < 12; ++channel) { ILibNativeTest_TurnChannelToStun(stun, turn, channel, (char*)junk, 1); }
	ILibNativeTest_TurnChannelToStun(stun, turn, 0x3FFF, (char*)junk, 1);
	ILibNativeTest_TurnChannelToStun(stun, turn, 0xFFFF, (char*)junk, 1);

	free(junk);
	ILibNativeTest_TurnDestroy(turn);
	ILibNativeTest_StunDestroy(stun);
}

// ---- Offer ownership ---------------------------------------------------------------------------------------------

static char* sdp_for(const char *ufrag, const char *pwd, int *len)
{
	static char sdp[1024];
	*len = snprintf(sdp, sizeof(sdp),
		"v=0\r\n"
		"a=ice-ufrag:%s\r\n"
		"a=ice-pwd:%s\r\n"
		"a=fingerprint:sha-256 00:11:22:33:44:55:66:77:88:99:AA:BB:CC:DD:EE:FF:00:11:22:33:44:55:66:77:88:99:AA:BB:CC:DD:EE:FF\r\n"
		"a=setup:actpass\r\n"
		"a=candidate:1 1 UDP 2122260223 192.168.1.5 50000 typ host\r\n", ufrag, pwd);
	return sdp;
}

// Allocates and scribbles over freed-sized chunks, so a stale pointer into freed scratch memory reads garbage
static void churn_heap(void)
{
	int i;
	void *blocks[64];
	for (i = 0; i < 64; ++i) { blocks[i] = malloc(2048); if (blocks[i] != NULL) { memset(blocks[i], 0xDD, 2048); } }
	for (i = 0; i < 64; ++i) { free(blocks[i]); }
}

TEST(test_sdp_to_block_credentials_are_block_backed)
{
	int len;
	char *sdp = sdp_for("abcd1234", "0123456789abcdef0123456789abcdef", &len);
	char *user = (char*)1, *pass = (char*)1;
	char *block = ILibNativeTest_SdpToBlock(sdp, len, &user, &pass);

	CHECK(block != NULL);
	if (block != NULL)
	{
		size_t size = ILibMemory_Size(block);
		churn_heap();
		// The spans lie in the returned block, which is the only storage that outlives the call
		CHECK(user >= block + 7 && user + 8 <= block + size);
		CHECK(pass >= block && pass + 32 <= block + size);
		CHECK_INT(user - block, 7);
		CHECK_INT((unsigned char)user[-1], 8);
		CHECK_INT((unsigned char)pass[-1], 32);
		CHECK_BYTES(user, "abcd1234", 8);
		CHECK_BYTES(pass, "0123456789abcdef0123456789abcdef", 32);
		ILibMemory_Free(block);
	}

	// A packet that cannot be converted clears the outputs
	{
		char bad[] = "v=0\r\na=ice-ufrag:abcd1234\r\na=ice-pwd:xyz\r\n";		// No fingerprint
		user = (char*)1; pass = (char*)1;
		CHECK(ILibNativeTest_SdpToBlock(bad, (int)strlen(bad), &user, &pass) == NULL);
		CHECK(user == NULL);
		CHECK(pass == NULL);
	}
}

TEST(test_remote_offer_replacement_ownership)
{
	void *conn = ILibNativeTest_WrapperCreate();
	int len;
	char first[1024], second[1024];
	char *sdp;
	char *oldBlock;
	int bad;

	sdp = sdp_for("aaaaaaaa", "11111111111111111111111111111111", &len);
	memcpy(first, sdp, (size_t)len);
	CHECK_INT(ILibNativeTest_WrapperReplaceRemoteOffer(conn, first, len), 1);
	churn_heap();
	CHECK(ILibNativeTest_WrapperRemoteBlock(conn) != NULL);
	CHECK_BYTES(ILibNativeTest_WrapperRemoteUsername(conn), "aaaaaaaa", 8);
	CHECK_BYTES(ILibNativeTest_WrapperRemotePassword(conn), "11111111111111111111111111111111", 32);
	CHECK(ILibNativeTest_WrapperRemoteUsername(conn) > ILibNativeTest_WrapperRemoteBlock(conn));
	CHECK(ILibNativeTest_WrapperRemoteUsername(conn) < ILibNativeTest_WrapperRemoteBlock(conn) + ILibMemory_Size(ILibNativeTest_WrapperRemoteBlock(conn)));
	CHECK_INT(ILibNativeTest_WrapperReplacementMarker(conn), 0);

	// A replacement installs the new block and its credentials together, and frees the previous block once
	sdp = sdp_for("bbbbbbbb", "22222222222222222222222222222222", &len);
	memcpy(second, sdp, (size_t)len);
	CHECK_INT(ILibNativeTest_WrapperReplaceRemoteOffer(conn, second, len), 1);
	churn_heap();
	CHECK_BYTES(ILibNativeTest_WrapperRemoteUsername(conn), "bbbbbbbb", 8);
	CHECK_BYTES(ILibNativeTest_WrapperRemotePassword(conn), "22222222222222222222222222222222", 32);
	CHECK_INT(ILibNativeTest_WrapperReplacementMarker(conn), 1);

	// A failed replacement leaves the previous offer, credentials, and block valid
	oldBlock = ILibNativeTest_WrapperRemoteBlock(conn);
	{
		char badSdp[] = "v=0\r\na=ice-ufrag:cccccccc\r\na=ice-pwd:3333\r\n";
		bad = ILibNativeTest_WrapperReplaceRemoteOffer(conn, badSdp, (int)strlen(badSdp));
	}
	CHECK_INT(bad, 0);
	churn_heap();
	CHECK(ILibNativeTest_WrapperRemoteBlock(conn) == oldBlock);
	CHECK_BYTES(ILibNativeTest_WrapperRemoteUsername(conn), "bbbbbbbb", 8);
	CHECK_BYTES(ILibNativeTest_WrapperRemotePassword(conn), "22222222222222222222222222222222", 32);

	// Destruction frees the one block that is owned. LeakSanitizer and ASan report any block freed twice or left behind.
	ILibNativeTest_WrapperDestroy(conn);
}

void test_webrtc_parse(void)
{
	test_sctp_common_chunk_lengths();
	test_sctp_init_parameters();
	test_sctp_sack_extents();
	test_sctp_data_cookie_forwardtsn_extents();
	test_sctp_abort_causes();
	test_sctp_reconfig_extents();
	test_sctp_process_rejects_before_mutating_state();
	test_sctp_process_init_parameter_zero_length_returns();
	test_sctp_initack_cookie_echo_capacity();
	test_sctp_process_sack_data_cookie_forwardtsn();
	test_sctp_process_reconfig();
	test_sctp_process_reconfig_response_capacity();
	test_data_channel_open_bounds();
	test_close_all_enumeration_capacity();
	test_stun_response_slots();
	test_turn_integrity_key_incremental();
	test_turn_refresh_builder();
	test_turn_allocate_retry_builder();
	test_turn_create_permission_builder();
	test_turn_send_indication_builder();
	test_turn_channel_binding_builder();
	test_turn_builder_body_limit();
	test_turn_stream_framing_stun();
	test_turn_stream_framing_channel_data();
	test_turn_channel_slot_mapping();
	test_sdp_to_block_credentials_are_block_backed();
	test_remote_offer_replacement_ownership();
}
