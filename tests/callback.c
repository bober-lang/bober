// C calling bober's functions tagged @C, which tests/callback.bob runs.
#include <stdbool.h>
#include <string.h>

typedef struct { int x, y; } point;
typedef struct { point from; point to; double weight; } edge;

long cb_sum(int a, long b, unsigned char c);
bool cb_odd(int n);
double cb_length(edge *e);
point cb_mid(edge *e);
const char *cb_unit(int n);
int cb_scale(const char *unit);
int cb_reenter(int depth);

// Structs by value, as each is passed: in vector registers, in one and two general ones, in memory, and once the
// registers have run out.
typedef struct { double x, y; } vec;
typedef struct { signed char a; short b; } small;
typedef struct { long n; double x; } mixed;
typedef struct { float x, y, z; } vec3;
double cb_vec(vec v);
int cb_small(small s, int n);
double cb_mixed(mixed m, unsigned char c, vec3 v);
double cb_edge(edge e, const char *unit);
double cb_many(vec a, vec b, vec c, vec d, vec e, long f, mixed g, long h, long i, long j, long k, mixed l, small m);
vec cb_turn(vec v);

/// Keep a C frame between each pair of Bober calls.
int bridge(int depth) { return cb_reenter(depth) + 1; }

/// What bober's functions give, called from C.
long numbers(void) { return cb_sum(-2, 5000000000, 200) + (cb_odd(3) && !cb_odd(4)); }

/// The length of an edge, which bober reads and doubles.
double length(void) {
	edge e = {{1, 2}, {4, 6}, 0.5};
	double l = cb_length(&e);
	return l + e.weight;
}

/// The middle of an edge, a struct bober returns.
int middle(void) {
	edge e = {{0, 0}, {4, 8}, 1};
	point m = cb_mid(&e);
	return m.x * 100 + m.y;
}

/// Each struct by value, which bober writes to, its own copy.
double values(void) {
	vec v = {1.5, 2};
	small s = {-3, 300};
	mixed m = {5000000000, 0.25};
	vec3 w = {1, 2, 4};
	edge e = {{1, 2}, {4, 6}, 0.5};
	double r = cb_vec(v) + cb_small(s, 1000) + cb_mixed(m, 200, w) + cb_edge(e, "m");
	return v.x == 1.5 && s.a == -3 && m.n == 5000000000 && w.z == 4 && e.weight == 0.5 && e.from.x == 1 ? r : -1;
}

/// More structs than registers.
double many(void) {
	vec a = {1, 2}, b = {3, 4}, c = {5, 6}, d = {7, 8}, e = {9, 10};
	mixed g = {20, 0.5}, l = {40, 0.25};
	small m = {-1, 2};
	return cb_many(a, b, c, d, e, 100, g, 200, 300, 400, 500, l, m);
}

/// A struct taken and given by value.
double turned(void) {
	vec v = cb_turn((vec){3, 4});
	return v.x * 10 + v.y;
}

/// Literals: a string bober gives, the same pointer each time, and one C gives.
int units(void) {
	const char *m = cb_unit(1);
	return strcmp(m, "m") == 0 && m == cb_unit(1) && strcmp(cb_unit(2), "kilometre") == 0
		? cb_scale("cm") + cb_scale(cb_unit(2)) : -1;
}
