#include <stdbool.h>

struct bits {
	bool a : 1, b : 1, c : 1;
};

int bit_flags(int x, bool clear_first) {
	struct bits s = {x > 0, x > 0, x > 0};
	if (clear_first) {
		s.a = false;
	}
	return s.a | s.b << 1 | s.c << 2;
}
