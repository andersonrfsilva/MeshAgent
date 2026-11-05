#include <stddef.h>
#include <stdint.h>
#include "t.h"
#include "meshcore/control_input_bounds.h"

TEST(test_control_bounds)
{
	const size_t cap = 65536;

	// Zero length must not dereference the pointer
	CHECK_INT(ControlInput_TrimTrailingCR(NULL, 0), 0);
	CHECK_INT(ControlInput_TrimTrailingCR("\r", 1), 0);
	CHECK_INT(ControlInput_TrimTrailingCR("abc", 3), 3);
	CHECK_INT(ControlInput_TrimTrailingCR("abc\r", 4), 3);
	CHECK_INT(ControlInput_TrimTrailingCR("a\r\r", 3), 2);

	CHECK(ControlInput_HexFits(0, cap));
	CHECK(ControlInput_HexFits(2 * (cap - 1), cap));
	CHECK(ControlInput_HexFits(2 * cap, cap));
	CHECK(!ControlInput_HexFits(2 * (cap + 1), cap));

	// Odd lengths decode to floor(length / 2)
	CHECK(ControlInput_HexFits(2 * cap + 1, cap));
	CHECK(!ControlInput_HexFits(2 * cap + 2, cap));
	CHECK(ControlInput_HexFits(2 * (cap - 1) + 1, cap));

	// Huge length: no multiplication, so no overflow
	CHECK(!ControlInput_HexFits((size_t)-1, cap));
	CHECK(ControlInput_HexFits((size_t)-1, (size_t)-1));
}
