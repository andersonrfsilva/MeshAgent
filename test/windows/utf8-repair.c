// The server closes the agent's connection on a text frame that is not valid UTF-8, so nothing invalid may get past the repair.
#ifdef WIN32
#include <winsock2.h>
#include <windows.h>
#endif
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "microstack/ILibParsers.h"
#include "microscript/duktape.h"
#include "microscript/ILibDuktape_Helpers.h"

// Other functions in ILibDuktape_Helpers.c need these to link; the test never reaches them.
void ILibDuktape_EventEmitter_Create(void) { abort(); }
void ILibDuktape_EventEmitter_GetEmitter(void) { abort(); }
void ILibDuktape_EventEmitter_RemoveAllListeners(void) { abort(); }
void ILibDuktape_EventEmitter_PrependOnce(void) { abort(); }

static int failures;
static void check(const char *name, const char *in, const char *expected)
{
	size_t len = strlen(in), outLen = len;
	char *fixed = ILibUTF8_Repair(in, len, &outLen);
	const char *out = fixed == NULL ? in : fixed;
	if (outLen != strlen(expected) || memcmp(out, expected, outLen) != 0) { printf("FAIL: %s [%.*s]\n", name, (int)outLen, out); ++failures; }
	free(fixed);
}
static duk_ret_t encode(duk_context *ctx)
{
	Duktape_PushRepairedCopy(ctx, 0);
	duk_json_encode(ctx, -1);
	return(1);
}
// raw() is command output as Buffer.toString() makes it: a string that holds console bytes
static duk_ret_t raw(duk_context *ctx) { duk_push_string(ctx, "servi\x87o n\xC6o conclu\xED" "do"); return(1); }
static void script(const char *name, const char *code)
{
	duk_context *ctx = duk_create_heap_default();
	duk_push_c_function(ctx, encode, 1); duk_put_global_string(ctx, "encode");
	duk_push_c_function(ctx, raw, 0); duk_put_global_string(ctx, "raw");
	if (duk_peval_string(ctx, code) != 0 || !duk_is_boolean(ctx, -1) || !duk_get_boolean(ctx, -1)) { printf("FAIL: %s [%s]\n", name, duk_safe_to_string(ctx, -1)); ++failures; }
	duk_destroy_heap(ctx);
}
static void scripts(void)
{
	script("letters survive", "/servi.o n.o conclu.do/.test(JSON.parse(encode({ result: raw() })).result)");
	script("frozen message", "'use strict'; var m = Object.freeze({ action: 'msg', result: raw(), n: 1 }); var r = JSON.parse(encode(m)); /n.o conclu.do/.test(r.result) && r.n === 1 && m.result === raw()");
	script("caller keeps its object", "var m = { result: raw(), inner: { a: 1 } }; encode(m); m.result === raw() && Object.keys(m).join() === 'result,inner'");
	script("read-only and getter", "var m = {}; Object.defineProperty(m, 'a', { value: raw(), enumerable: true }); Object.defineProperty(m, 'b', { get: raw, enumerable: true }); Object.defineProperty(m, 'c', { value: 1 }); var r = JSON.parse(encode(m)); Object.keys(r).join() === 'a,b' && r.a === r.b");
	script("same JSON otherwise", "function T() { this.x = 1; } T.prototype.toJSON = function () { return { t: this.x }; }; var all = [{ a: 'b', u: undefined, f: function () { }, n: null, d: new Date(0), l: [1, 'x'], o: { p: 1 }, __proto__x: 2 }, [1, 'a'], new T(), {}, new Date(0)]; all.every(function (v) { return encode(v) === JSON.stringify(v); })");
}
int main(void)
{
	unsigned char noise[64];
	unsigned int seed = 1, i, j;

#ifdef WIN32
	UINT cp = GetOEMCP();
	// a-acute, e-acute and c-cedilla have the same byte in code pages 437 and 850
	if (cp == 437 || cp == 850)
	{
		check("oem", "M\xA0scara, s\x82rie, servi\x87o", "M\xC3\xA1scara, s\xC3\xA9rie, servi\xC3\xA7o");
		check("mixed", "\xC3\xA3 \xA0", "\xC3\xA3 \xC3\xA1");
	}
	if (cp == 850) { check("tilde keeps the next letter", "n\xC6o", "n\xC3\xA3o"); }
#else
	check("stray byte", "n\xE3o", "n\xEF\xBF\xBDo");
#endif
	scripts();
	check("valid", "a\xC3\xA3\xE2\x82\xAC\xF0\x9F\x98\x80", "a\xC3\xA3\xE2\x82\xAC\xF0\x9F\x98\x80");
	check("surrogate pair", "x\xED\xA0\xBD\xED\xB8\x80y", "x\xF0\x9F\x98\x80y");
	check("empty", "", "");

	for (i = 0; i < 1000000; ++i)
	{
		size_t len = i % sizeof(noise), outLen = 0, again = 0;
		char *fixed;
		for (j = 0; j < len; ++j) { seed = seed * 1103515245 + 12345; noise[j] = (unsigned char)((seed >> 16) & 1 ? 0xE0 | (seed >> 20) : (seed >> 20)); }
		fixed = ILibUTF8_Repair((char*)noise, len, &outLen);
#ifdef WIN32
		if (MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, fixed == NULL ? (char*)noise : fixed, (int)(fixed == NULL ? len : outLen), NULL, 0) == 0 && len > 0) { printf("FAIL: noise %u is not UTF-8\n", i); return(1); }
#endif
		if (fixed != NULL && ILibUTF8_Repair(fixed, outLen, &again) != NULL) { printf("FAIL: noise %u changes twice\n", i); return(1); }
		if (fixed != NULL && outLen > len * 3) { printf("FAIL: noise %u overflows\n", i); return(1); }
		free(fixed);
	}
	if (failures != 0) { return(1); }
	printf("UTF8_REPAIR PASS\n");
	return(0);
}
