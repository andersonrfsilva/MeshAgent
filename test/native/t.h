#ifndef ILIB_NATIVE_T_H
#define ILIB_NATIVE_T_H

#include <stdio.h>
#include <string.h>

extern int failures;

#define TEST(name) void name(void)

#define CHECK(x) do { if (!(x)) { printf("%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #x); ++failures; } } while (0)

#define CHECK_INT(actual, expected) do { \
	long long t_a_ = (long long)(actual); \
	long long t_e_ = (long long)(expected); \
	if (t_a_ != t_e_) { printf("%s:%d: CHECK_INT failed: %s == %lld, expected %lld\n", __FILE__, __LINE__, #actual, t_a_, t_e_); ++failures; } \
} while (0)

#define CHECK_BYTES(actual, expected, length) do { \
	const void *t_a_ = (actual); \
	const void *t_e_ = (expected); \
	size_t t_n_ = (size_t)(length); \
	if (memcmp(t_a_, t_e_, t_n_) != 0) { printf("%s:%d: CHECK_BYTES failed: %s differs from %s (%zu bytes)\n", __FILE__, __LINE__, #actual, #expected, t_n_); ++failures; } \
} while (0)

void test_datastore(void);
void test_digest(void);
void test_websocket(void);
void test_timer_identity(void);
void test_kvm_safety(void);
void test_microstack_fixes(void);
void test_leftovers(void);

#endif
