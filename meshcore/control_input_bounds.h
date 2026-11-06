#ifndef CONTROL_INPUT_BOUNDS_H
#define CONTROL_INPUT_BOUNDS_H

#include <stddef.h>

// Drop at most one trailing CR. Never reads value when length is 0.
static size_t ControlInput_TrimTrailingCR(const char *value, size_t length)
{
	if (length > 0 && value[length - 1] == 13) { --length; }
	return length;
}

// Returns non-zero if hexLength hex characters decode into at most capacity bytes (floor(hexLength / 2)).
static int ControlInput_HexFits(size_t hexLength, size_t capacity)
{
	return (hexLength / 2 <= capacity);
}

#endif
