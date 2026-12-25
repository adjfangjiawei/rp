/* MPC 用到的 MPFR 4 的函数，MPFR 3 中没有 */
#include <mpfr.h>

int mpfr_cmpabs_ui(mpfr_srcptr x, unsigned long number) {
    mpfr_t absolute;
    *absolute = *x; /* 只借用其中的数字，不必释放 */
    absolute->_mpfr_sign = 1;
    return mpfr_cmp_ui(absolute, number);
}

/* a*b 加上或减去 c*d：两个积都是精确的，因此只舍入一次 */
static int combine(mpfr_ptr result, mpfr_srcptr a, mpfr_srcptr b, mpfr_srcptr c, mpfr_srcptr d, int negative, mpfr_rnd_t mode) {
    mpfr_t left, right;
    int inexact;
    mpfr_init2(left, mpfr_get_prec(a) + mpfr_get_prec(b));
    mpfr_init2(right, mpfr_get_prec(c) + mpfr_get_prec(d));
    mpfr_mul(left, a, b, MPFR_RNDN);
    mpfr_mul(right, c, d, MPFR_RNDN);
    inexact = negative ? mpfr_sub(result, left, right, mode) : mpfr_add(result, left, right, mode);
    mpfr_clear(left);
    mpfr_clear(right);
    return inexact;
}
int mpfr_fmma(mpfr_ptr result, mpfr_srcptr a, mpfr_srcptr b, mpfr_srcptr c, mpfr_srcptr d, mpfr_rnd_t mode) {
    return combine(result, a, b, c, d, 0, mode);
}
int mpfr_fmms(mpfr_ptr result, mpfr_srcptr a, mpfr_srcptr b, mpfr_srcptr c, mpfr_srcptr d, mpfr_rnd_t mode) {
    return combine(result, a, b, c, d, 1, mode);
}
