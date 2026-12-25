#pragma once
#include <cmath>

inline void sheikah_product(const double* a, const double* b, double* out)
{
	for (int i = 0; i < 16; i++)
	{
		const double* row = a + (i & ~3);
		const double* column = b + (i & 3);
		out[i] = row[0] * column[0] + row[1] * column[4] + row[2] * column[8] + row[3] * column[12];
	}
}

inline bool sheikah_inverse(const double* m, double* out)
{
	const double *a = m, *b = m + 4, *c = m + 8, *d = m + 12;
	auto minor = [](const double* p, const double* q, int i, int j) { return p[i] * q[j] - p[j] * q[i]; };
	const double u01 = minor(a, b, 0, 1), u02 = minor(a, b, 0, 2), u03 = minor(a, b, 0, 3), u12 = minor(a, b, 1, 2), u13 = minor(a, b, 1, 3), u23 = minor(a, b, 2, 3);
	const double l01 = minor(c, d, 0, 1), l02 = minor(c, d, 0, 2), l03 = minor(c, d, 0, 3), l12 = minor(c, d, 1, 2), l13 = minor(c, d, 1, 3), l23 = minor(c, d, 2, 3);
	const double k = 1.0 / (u01 * l23 - u02 * l13 + u03 * l12 + u12 * l03 - u13 * l02 + u23 * l01);
	if (!std::isfinite(k))
		return false;
	const double made[16] = {
		b[1] * l23 - b[2] * l13 + b[3] * l12, a[2] * l13 - a[1] * l23 - a[3] * l12, d[1] * u23 - d[2] * u13 + d[3] * u12, c[2] * u13 - c[1] * u23 - c[3] * u12,
		b[2] * l03 - b[0] * l23 - b[3] * l02, a[0] * l23 - a[2] * l03 + a[3] * l02, d[2] * u03 - d[0] * u23 - d[3] * u02, c[0] * u23 - c[2] * u03 + c[3] * u02,
		b[0] * l13 - b[1] * l03 + b[3] * l01, a[1] * l03 - a[0] * l13 - a[3] * l01, d[0] * u13 - d[1] * u03 + d[3] * u01, c[1] * u03 - c[0] * u13 - c[3] * u01,
		b[1] * l02 - b[0] * l12 - b[2] * l01, a[0] * l12 - a[1] * l02 + a[2] * l01, d[1] * u02 - d[0] * u12 - d[2] * u01, c[0] * u12 - c[1] * u02 + c[2] * u01,
	};
	for (int i = 0; i < 16; i++)
		out[i] = made[i] * k;
	return true;
}
