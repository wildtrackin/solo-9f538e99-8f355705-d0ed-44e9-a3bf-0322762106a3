/*
 * refgen: 用细网格（默认 n=960）生成测试基准值。
 * 用法: refgen [n]
 */
#include "vacsolve.h"

#include <cstdio>
#include <cstdlib>

static void report(unsigned int mask, const char *name, int n) {
    vacsolve_result_t *r = vacsolve_solve_grid(mask, n);
    if (!r) {
        std::printf("%-14s n=%d SOLVE FAILED\n", name, n);
        return;
    }
    std::printf("%-14s n=%d leak=%.8f avgs=", name, n, vacsolve_leak(r));
    for (int c = 1; c <= 9; ++c)
        std::printf(" %.8f", vacsolve_cell_avg(r, c));
    std::printf("\n");
    vacsolve_free(r);
}

int main(int argc, char **argv) {
    int n = argc > 1 ? std::atoi(argv[1]) : 960;
    /* 场景掩码：位 i 置 1 表示第 i+1 格敞开 */
    const unsigned int A = 1u << 1;        /* 甲：空 2 号 */
    const unsigned int B_NONE = (1u << 0) | (1u << 4); /* 乙：空 1、5 号 */
    const unsigned int B_COVER1 = 1u << 4; /* 盖 1 号 -> 空 5 号 */
    const unsigned int B_COVER5 = 1u << 0; /* 盖 5 号 -> 空 1 号 */
    const unsigned int B_BOTH = 0u;        /* 全盖 */

    report(A, "A(open2)", n);
    report(B_NONE, "B(open1,5)", n);
    report(B_COVER1, "B(open5)", n);
    report(B_COVER5, "B(open1)", n);
    report(B_BOTH, "B(none)", n);

    /* 场景：先接甲（0 封板），再接乙（盖 1 号） */
    vacsolve_result_t *ra = vacsolve_solve_grid(A, n);
    vacsolve_result_t *rb = vacsolve_solve_grid(B_COVER1, n);
    double P = vacsolve_pump_pressure(vacsolve_leak(ra) + vacsolve_leak(rb));
    double amin = 1e9, bmin = 1e9;
    for (int c = 1; c <= 9; ++c) {
        if (c != 2)
            amin = amin < vacsolve_cell_avg(ra, c) ? amin : vacsolve_cell_avg(ra, c);
        if (c != 1 && c != 5)
            bmin = bmin < vacsolve_cell_avg(rb, c) ? bmin : vacsolve_cell_avg(rb, c);
    }
    std::printf("scenario n=%d P=%.8f A_min=%.8f B_min=%.8f\n", n, P, P * amin, P * bmin);
    vacsolve_free(ra);
    vacsolve_free(rb);
    return 0;
}
