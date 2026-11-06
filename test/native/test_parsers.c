#include <stdlib.h>
#include <string.h>
#include "ILibParsers.h"
#include "t.h"

int failures = 0;

TEST(test_parse_string_split)
{
	char input[] = "a,b,c";
	struct parser_result *r = ILibParseString(input, 0, 5, ",", 1);
	struct parser_result_field *f;

	CHECK(r != NULL);
	if (r == NULL) { return; }
	CHECK_INT(r->NumResults, 3);
	f = r->FirstResult;
	CHECK(f != NULL);
	if (f != NULL)
	{
		CHECK_INT(f->datalength, 1);
		CHECK_BYTES(f->data, "a", 1);
		f = f->NextResult;
	}
	CHECK(f != NULL);
	if (f != NULL)
	{
		CHECK_INT(f->datalength, 1);
		CHECK_BYTES(f->data, "b", 1);
		f = f->NextResult;
	}
	CHECK(f != NULL);
	if (f != NULL)
	{
		CHECK_INT(f->datalength, 1);
		CHECK_BYTES(f->data, "c", 1);
	}
	ILibDestructParserResults(r);
}

TEST(test_trim_string)
{
	char input[] = " \t abc \t ";
	char *p = input;
	size_t len = ILibTrimString(&p, strlen(input));

	CHECK(p == input + 3);
	CHECK_INT(len, 3);
	CHECK_BYTES(p, "abc", 3);
}

TEST(test_base64_roundtrip)
{
	unsigned char data[6] = { 0x00, 0x01, 0xff, 0x00, 0x7f, 0x80 };
	unsigned char *enc = NULL;
	unsigned char *dec = NULL;
	int encLen = ILibBase64Encode(data, (int)sizeof(data), &enc);
	int decLen;

	CHECK(enc != NULL);
	CHECK_INT(encLen, 8);
	if (enc == NULL) { return; }
	decLen = ILibBase64Decode(enc, encLen, &dec);
	CHECK(dec != NULL);
	CHECK_INT(decLen, (int)sizeof(data));
	if (dec != NULL && decLen == (int)sizeof(data)) { CHECK_BYTES(dec, data, sizeof(data)); }
	free(enc);
	free(dec);
}

static struct ILibXMLNode* parse_xml_exact(const char *text, size_t len)
{
	// Exact-size heap copy so ASan sees any overread
	char *buf = (char*)malloc(len);
	struct ILibXMLNode *node;

	if (buf == NULL && len > 0) { ILIBCRITICALEXIT(254); }
	if (len > 0) { memcpy(buf, text, len); }
	node = ILibParseXML(buf, 0, len);
	free(buf);
	return node;
}

TEST(test_xml_malformed)
{
	// Empty input returns an allocated, zeroed node
	struct ILibXMLNode *node = parse_xml_exact("", 0);

	CHECK(node != NULL);
	if (node != NULL) { CHECK(node->Next == NULL); }
	ILibDestructXMLNodeList(node);

	// Unterminated comments only need to be read safely
	ILibDestructXMLNodeList(parse_xml_exact("<!--", 4));
	ILibDestructXMLNodeList(parse_xml_exact("<!--x", 5));
}

void test_webrtc_parse(void);
void test_serverid(void);
void test_control_bounds(void);

int main(void)
{
	test_parse_string_split();
	test_trim_string();
	test_base64_roundtrip();
	test_xml_malformed();
	test_datastore();
	test_digest();
	test_webrtc_parse();
	test_websocket();
	test_serverid();
	test_control_bounds();
	test_timer_identity();
	test_kvm_safety();
	test_microstack_fixes();
	test_leftovers();

	if (failures != 0) { printf("%d check(s) failed\n", failures); }
	return failures == 0 ? 0 : 1;
}
