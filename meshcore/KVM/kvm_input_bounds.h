#ifndef KVM_INPUT_BOUNDS_H
#define KVM_INPUT_BOUNDS_H

#include <stddef.h>
#include <string.h>
#include "../meshdefines.h"

// Platform independent KVM input frame validation. A frame is a 4 byte header
// (16 bit big-endian type, 16 bit big-endian total size including the header)
// followed by a payload.

#define KVM_FRAME_HEADER_SIZE 4

// Decode one frame header from `block`. Returns 1 when a complete, well-formed frame is
// available (*type and *consumed set, *consumed == declared size). Returns 0 otherwise and
// *consumed holds the number of bytes to skip: 0 when more data is needed, or the header
// size when the declared size is below the header size. Payload bytes are never read.
static int kvm_input_frame(const char* block, int blocklen, unsigned short* type, int* consumed)
{
	const unsigned char* b = (const unsigned char*)block;
	unsigned int size;

	*type = 0;
	*consumed = 0;
	if (blocklen < KVM_FRAME_HEADER_SIZE) { return 0; }
	size = ((unsigned int)b[2] << 8) | (unsigned int)b[3];
	if (size < KVM_FRAME_HEADER_SIZE) { *consumed = KVM_FRAME_HEADER_SIZE; return 0; }
	if ((int)size > blocklen) { return 0; }
	*type = (unsigned short)(((unsigned int)b[0] << 8) | (unsigned int)b[1]);
	*consumed = (int)size;
	return 1;
}

// Minimum payload checks for commands that read fixed offsets. `block` holds a complete
// frame of `size` bytes. Returns 1 when the command may be dispatched.
static int kvm_input_payload_ok(unsigned short type, int size, const char* block)
{
	switch (type)
	{
	case MNG_KVM_FRAME_RATE_TIMER:
	case MNG_KVM_SET_DISPLAY:
		return size >= 6;
	case MNG_KVM_TOUCH:
		if (size < 5) { return 0; }
		if (block[4] == 1) { return size >= 14; }
		return 1;
	default:
		return 1;
	}
}

// Validate a display selection. With physical monitors (monitor_count > 0) valid values are
// 65535 (all monitors) and 1..monitor_count; otherwise a legacy X11 screen 0..screen_count-1.
static int kvm_input_display_ok(int monitor_count, int screen_count, unsigned short value)
{
	if (monitor_count > 0) { return value == 65535 || (value >= 1 && value <= monitor_count); }
	return screen_count > 0 && (int)value < screen_count;
}

// Drop the first `ptr` consumed bytes from a pending-input buffer of `len` bytes and return the
// new pending length. Never reads or writes outside buf[0..len).
static int kvm_input_compact(char* buf, int len, int ptr)
{
	if (ptr <= 0) { return len; }
	if (ptr >= len) { return 0; }
	memmove(buf, buf + ptr, (size_t)(len - ptr));
	return len - ptr;
}

// Number of bytes that may still be appended to a pending buffer of `capacity` holding `len`
// bytes. Returns 0 when the buffer is full, or when the pending header declares a frame that
// can never fit in `capacity`; callers must end the input session in that case.
static int kvm_input_room(const char* buf, int len, int capacity)
{
	if (len >= capacity) { return 0; }
	if (len >= KVM_FRAME_HEADER_SIZE)
	{
		unsigned int size = ((unsigned int)(unsigned char)buf[2] << 8) | (unsigned int)(unsigned char)buf[3];
		if ((int)size > capacity) { return 0; }
	}
	return capacity - len;
}

#endif
