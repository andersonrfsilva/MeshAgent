#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include "t.h"
#include "meshcore/KVM/kvm_input_bounds.h"
#include "meshcore/KVM/kvm_crc.h"


// Build a frame: header + payload bytes (all zero), total `size` bytes, into a heap block of exactly `alloc` bytes.
static char *make_frame(unsigned short type, unsigned short size, int alloc)
{
	char *b = (char *)calloc(1, alloc > 0 ? (size_t)alloc : 1);
	if (alloc >= 4)
	{
		b[0] = (char)(type >> 8); b[1] = (char)(type & 0xff);
		b[2] = (char)(size >> 8); b[3] = (char)(size & 0xff);
	}
	return b;
}

TEST(test_kvm_frame_header)
{
	unsigned short type = 99;
	int consumed = -1;
	int n;
	char *b;

	// Fewer than 4 bytes available: incomplete, nothing consumed.
	for (n = 0; n < 4; n++)
	{
		b = make_frame(13, 6, n);
		CHECK_INT(kvm_input_frame(b, n, &type, &consumed), 0);
		CHECK_INT(consumed, 0);
		free(b);
	}
	// Declared sizes 0..3: skip the 4 header bytes, never dispatch.
	for (n = 0; n < 4; n++)
	{
		b = make_frame(13, (unsigned short)n, 4);
		CHECK_INT(kvm_input_frame(b, 4, &type, &consumed), 0);
		CHECK_INT(consumed, 4);
		free(b);
	}
	// Six byte frame with only five bytes present: incomplete, payload never read.
	b = make_frame(13, 6, 5);
	CHECK_INT(kvm_input_frame(b, 5, &type, &consumed), 0);
	CHECK_INT(consumed, 0);
	free(b);
	// Complete frame.
	b = make_frame(13, 6, 6);
	CHECK_INT(kvm_input_frame(b, 6, &type, &consumed), 1);
	CHECK_INT(consumed, 6);
	CHECK_INT(type, 13);
	free(b);
	// Header-only frame is complete and consumed.
	b = make_frame(6, 4, 4);
	CHECK_INT(kvm_input_frame(b, 4, &type, &consumed), 1);
	CHECK_INT(consumed, 4);
	CHECK_INT(type, 6);
	free(b);
	// High-bit type/size decode as unsigned.
	b = make_frame(0xff01, 0x8000, 4);
	CHECK_INT(kvm_input_frame(b, 4, &type, &consumed), 0);
	CHECK_INT(consumed, 0);
	free(b);
}

TEST(test_kvm_payload_bounds)
{
	char *b;
	int size;

	// Frame rate and display selection need six bytes.
	for (size = 4; size < 6; size++)
	{
		b = make_frame(MNG_KVM_FRAME_RATE_TIMER, (unsigned short)size, size);
		CHECK_INT(kvm_input_payload_ok(MNG_KVM_FRAME_RATE_TIMER, size, b), 0);
		free(b);
		b = make_frame(MNG_KVM_SET_DISPLAY, (unsigned short)size, size);
		CHECK_INT(kvm_input_payload_ok(MNG_KVM_SET_DISPLAY, size, b), 0);
		free(b);
	}
	b = make_frame(MNG_KVM_FRAME_RATE_TIMER, 6, 6);
	CHECK_INT(kvm_input_payload_ok(MNG_KVM_FRAME_RATE_TIMER, 6, b), 1);
	free(b);
	b = make_frame(MNG_KVM_SET_DISPLAY, 6, 6);
	CHECK_INT(kvm_input_payload_ok(MNG_KVM_SET_DISPLAY, 6, b), 1);
	free(b);

	// Touch: discriminator needs 5 bytes, version 1 needs 14.
	b = make_frame(MNG_KVM_TOUCH, 4, 4);
	CHECK_INT(kvm_input_payload_ok(MNG_KVM_TOUCH, 4, b), 0);
	free(b);
	for (size = 5; size < 14; size++)
	{
		b = make_frame(MNG_KVM_TOUCH, (unsigned short)size, size);
		b[4] = 1;
		CHECK_INT(kvm_input_payload_ok(MNG_KVM_TOUCH, size, b), 0);
		free(b);
	}
	b = make_frame(MNG_KVM_TOUCH, 14, 14);
	b[4] = 1;
	CHECK_INT(kvm_input_payload_ok(MNG_KVM_TOUCH, 14, b), 1);
	free(b);
	// Version 2 is delegated, only the discriminator is required here.
	b = make_frame(MNG_KVM_TOUCH, 5, 5);
	b[4] = 2;
	CHECK_INT(kvm_input_payload_ok(MNG_KVM_TOUCH, 5, b), 1);
	free(b);

	// Unknown and other commands pass through (handled by their own size checks).
	b = make_frame(200, 4, 4);
	CHECK_INT(kvm_input_payload_ok(200, 4, b), 1);
	free(b);
	b = make_frame(MNG_KVM_KEY, 4, 4);
	CHECK_INT(kvm_input_payload_ok(MNG_KVM_KEY, 4, b), 1);
	free(b);
}

TEST(test_kvm_display_range)
{
	// Legacy X11 screens: valid IDs 0..count-1.
	CHECK_INT(kvm_input_display_ok(0, 2, 0), 1);
	CHECK_INT(kvm_input_display_ok(0, 2, 1), 1);
	CHECK_INT(kvm_input_display_ok(0, 2, 2), 0);
	CHECK_INT(kvm_input_display_ok(0, 2, 65535), 0);
	CHECK_INT(kvm_input_display_ok(0, 0, 0), 0);
	CHECK_INT(kvm_input_display_ok(0, -1, 0), 0);
	// Physical monitors: 65535 or 1..N.
	CHECK_INT(kvm_input_display_ok(3, 1, 0), 0);
	CHECK_INT(kvm_input_display_ok(3, 1, 1), 1);
	CHECK_INT(kvm_input_display_ok(3, 1, 3), 1);
	CHECK_INT(kvm_input_display_ok(3, 1, 4), 0);
	CHECK_INT(kvm_input_display_ok(3, 1, 65535), 1);
}

// Drain every complete frame from buf[0..len) using the production helpers; returns frames seen.
static int drain(char *buf, int *len, int *types, int maxtypes, int *seen)
{
	int ptr = 0, consumed, dispatched = 0;
	unsigned short type;

	for (;;)
	{
		int ok = kvm_input_frame(buf + ptr, *len - ptr, &type, &consumed);
		if (consumed == 0) { break; }
		if (ok && kvm_input_payload_ok(type, consumed, buf + ptr))
		{
			if (*seen < maxtypes) { types[*seen] = type; }
			(*seen)++;
			dispatched++;
		}
		ptr += consumed;
	}
	*len = kvm_input_compact(buf, *len, ptr);
	return dispatched;
}

TEST(test_kvm_fragmented_input)
{
	char buf[64];
	unsigned char cmd[6] = { 0, MNG_KVM_FRAME_RATE_TIMER, 0, 6, 0x00, 0x32 };
	int len = 0, seen = 0, types[8], room;

	// 1 + 3 + 2 byte fragments of one command: dispatched exactly once, on the last piece.
	memcpy(buf + len, cmd, 1); len += 1;
	CHECK_INT(drain(buf, &len, types, 8, &seen), 0);
	CHECK_INT(len, 1);
	memcpy(buf + len, cmd + 1, 3); len += 3;
	CHECK_INT(drain(buf, &len, types, 8, &seen), 0);
	CHECK_INT(len, 4);
	memcpy(buf + len, cmd + 4, 2); len += 2;
	CHECK_INT(drain(buf, &len, types, 8, &seen), 1);
	CHECK_INT(len, 0);
	CHECK_INT(seen, 1);
	CHECK_INT(types[0], MNG_KVM_FRAME_RATE_TIMER);

	// Two commands plus a trailing partial header: leftover is exactly the partial header.
	seen = 0;
	memcpy(buf, cmd, 6);
	memcpy(buf + 6, cmd, 6);
	buf[12] = 0; buf[13] = (char)MNG_KVM_SET_DISPLAY;
	len = 14;
	CHECK_INT(drain(buf, &len, types, 8, &seen), 2);
	CHECK_INT(len, 2);
	CHECK(buf[0] == 0 && buf[1] == (char)MNG_KVM_SET_DISPLAY);

	// Malformed declared size (< 4) between valid frames is skipped, the frames after it survive.
	seen = 0;
	memcpy(buf, cmd, 6);
	buf[6] = 0; buf[7] = 99; buf[8] = 0; buf[9] = 2; // size 2: skip 4 header bytes
	memcpy(buf + 10, cmd, 6);
	len = 16;
	CHECK_INT(drain(buf, &len, types, 8, &seen), 2);
	CHECK_INT(len, 0);

	// Short payload frame is consumed without being dispatched.
	seen = 0;
	buf[0] = 0; buf[1] = (char)MNG_KVM_SET_DISPLAY; buf[2] = 0; buf[3] = 4;
	len = 4;
	CHECK_INT(drain(buf, &len, types, 8, &seen), 0);
	CHECK_INT(len, 0);

	// Room: full buffer or a frame that can never fit means no room.
	len = 0;
	CHECK_INT(kvm_input_room(buf, len, 64), 64);
	len = 10;
	CHECK_INT(kvm_input_room(buf, len, 64), 54);
	CHECK_INT(kvm_input_room(buf, 64, 64), 0);
	buf[0] = 0; buf[1] = 1; buf[2] = 0x04; buf[3] = 0x00; // declares 1024 bytes > capacity 64
	CHECK_INT(kvm_input_room(buf, 4, 64), 0);
	room = kvm_input_room(buf, 3, 64);
	CHECK_INT(room, 61);
}

TEST(test_kvm_input_exceeds_history)
{
	// More than 30000 historical bytes flow through a 30000 byte buffer while only a few bytes
	// stay pending; every command must be dispatched exactly once.
	char *buf = (char *)calloc(1, 30000);
	unsigned char cmd[6] = { 0, MNG_KVM_FRAME_RATE_TIMER, 0, 6, 0x00, 0x32 };
	int len = 0, seen = 0, types[1], total = 0, i, room;

	for (i = 0; i < 12000; i++)
	{
		// Feed 4 bytes then 2 bytes per command, so a partial frame is always pending between reads.
		room = kvm_input_room(buf, len, 30000);
		CHECK(room >= 4);
		memcpy(buf + len, cmd, 4); len += 4;
		total += 4;
		drain(buf, &len, types, 1, &seen);
		CHECK_INT(len, 4);
		room = kvm_input_room(buf, len, 30000);
		CHECK(room >= 2);
		memcpy(buf + len, cmd + 4, 2); len += 2;
		total += 2;
		drain(buf, &len, types, 1, &seen);
		CHECK_INT(len, 0);
	}
	CHECK_INT(seen, 12000);
	CHECK(total > 30000);
	free(buf);
}

// Reference hash over exactly `n` bytes using explicit unsigned byte assembly.
static uint32_t ref_row(uint32_t h, const unsigned char *p, size_t n)
{
	while (n > 0)
	{
		uint32_t w = 0;
		size_t k = n < 4 ? n : 4, j;
		for (j = 0; j < k; j++) { w |= (uint32_t)p[j] << (8 * j); } // little endian host (x86-64 test host)
		h += (h << 1) + (h << 4) + (h << 7) + (h << 8) + (h << 24);
		h ^= w;
		p += k;
		n -= k;
	}
	return h;
}

TEST(test_kvm_crc_row)
{
	static const size_t sizes[] = { 0, 1, 2, 3, 4, 5, 96 };
	size_t s, i;

	for (s = 0; s < sizeof(sizes) / sizeof(sizes[0]); s++)
	{
		size_t n = sizes[s];
		unsigned char *a = (unsigned char *)malloc(n > 0 ? n : 1); // exact size: ASan flags any over-read
		unsigned char *b = (unsigned char *)malloc(n > 0 ? n : 1);
		uint32_t h1, h2;

		for (i = 0; i < n; i++) { a[i] = (unsigned char)(i * 37 + 11); }
		memcpy(b, a, n);
		h1 = kvm_crc_row(0, a, n);
		h2 = kvm_crc_row(0, b, n);
		CHECK_INT(h1, h2);
		CHECK_INT(h1, ref_row(0, a, n));
		if (n > 0)
		{
			b[n - 1] ^= 0x5a;
			CHECK(kvm_crc_row(0, b, n) != h1);
		}
		free(a);
		free(b);
	}
}

TEST(test_kvm_crc_tile)
{
	// 3 x 2 pixel desktop (stride 3 px) of exactly 18 bytes; the final tile row ends at the allocation end.
	int stride = 3, w = 3, h = 2;
	size_t size = (size_t)stride * h * 3, i;
	unsigned char *d = (unsigned char *)malloc(size);
	unsigned char *copy = (unsigned char *)malloc(size);
	uint32_t whole, expect;

	for (i = 0; i < size; i++) { d[i] = (unsigned char)(i * 13 + 5); }
	memcpy(copy, d, size);
	whole = kvm_crc_tile(d, (long long)size, stride, 0, 0, w, h);
	expect = ref_row(ref_row(0, d, 9), d + 9, 9);
	CHECK_INT(whole, expect);
	CHECK_INT(kvm_crc_tile(copy, (long long)size, stride, 0, 0, w, h), whole);
	copy[size - 1] ^= 1;
	CHECK(kvm_crc_tile(copy, (long long)size, stride, 0, 0, w, h) != whole);

	// Rows outside the buffer are skipped instead of read.
	CHECK_INT(kvm_crc_tile(d, (long long)size, stride, 0, 2, w, h), 0);
	CHECK_INT(kvm_crc_tile(d, (long long)size, stride, -1, 0, w, h), 0);
	CHECK_INT(kvm_crc_tile(d, 0, stride, 0, 0, w, h), 0);
	CHECK_INT(kvm_crc_tile(d, (long long)size, 2147483647, 0, 2147483647, 2147483647, 1), 0);
	free(d);
	free(copy);
}

void test_kvm_safety(void)
{
	test_kvm_frame_header();
	test_kvm_payload_bounds();
	test_kvm_display_range();
	test_kvm_fragmented_input();
	test_kvm_input_exceeds_history();
	test_kvm_crc_row();
	test_kvm_crc_tile();
}
