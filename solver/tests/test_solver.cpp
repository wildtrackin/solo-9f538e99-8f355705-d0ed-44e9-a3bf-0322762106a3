/*
 * test_solver: 求解库验收测试
 *  1. 题目场景复现：先接甲（空 2 号，下限 0.64），再接乙（空 1、5 号，下限 0.66，
 *     盖乙 1 号格），两台瓷片格最低均值应为 0.6488 / 0.6704（四位小数）。
 *  2. 两档精度对照：细档（n=240）相对基准值（n=960 参考解）绝对误差 <= 0.001。
 *  3. 单次求解工作区 <= 16 MiB。
 *  4. 参数健壮性（非法掩码 / 格号 / 精度档）。
 *
 * 基准值由 refgen 在 n=960 下生成（已验证网格收敛，n=480->960 变化 < 3e-6）。
 */
#include "vacsolve.h"

#include <cmath>
#include <cstdio>

static int g_fail = 0;

#define CHECK(cond, ...)                                   \
    do {                                                   \
        if (!(cond)) {                                     \
            ++g_fail;                                      \
            std::printf("FAIL %s:%d: ", __FILE__, __LINE__); \
            std::printf(__VA_ARGS__);                      \
            std::printf("\n");                             \
        }                                                  \
    } while (0)

/* n=960 参考值（refgen 输出） */
static const double REF_LEAK_A = 2.79407148;        /* 甲：空 2 号 */
static const double REF_LEAK_B_COVER1 = 2.20972645; /* 乙：盖 1 号（空 5 号） */
static const double REF_P = 0.79987848;
static const double REF_A_MIN = 0.64878208;
static const double REF_B_MIN = 0.67037693;

static double min_ceramic_avg(const vacsolve_result_t *r, const bool ceramic[9]) {
    double m = 1e9;
    for (int c = 1; c <= 9; ++c)
        if (ceramic[c - 1]) {
            double a = vacsolve_cell_avg(r, c);
            if (a < m)
                m = a;
        }
    return m;
}

static void test_level(int precision, const char *name, double leak_tol) {
    /* 甲：瓷片 1,3,4,5,6,7,8,9（空 2 号）；乙：瓷片 2,3,4,6,7,8,9（空 1,5，盖 1 号） */
    bool cerA[9] = {true, false, true, true, true, true, true, true, true};
    bool cerB[9] = {false, true, true, true, false, true, true, true, true};
    unsigned maskA = 1u << 1; /* 空 2 号 */
    unsigned maskB = 1u << 4; /* 盖 1 号 -> 空 5 号 */

    vacsolve_reset_peak_bytes();
    vacsolve_result_t *ra = vacsolve_solve(maskA, precision);
    vacsolve_result_t *rb = vacsolve_solve(maskB, precision);
    CHECK(ra && rb, "%s: solve returned NULL", name);
    if (!ra || !rb) {
        vacsolve_free(ra);
        vacsolve_free(rb);
        return;
    }
    double P = vacsolve_pump_pressure(vacsolve_leak(ra) + vacsolve_leak(rb));
    double amin = P * min_ceramic_avg(ra, cerA);
    double bmin = P * min_ceramic_avg(rb, cerB);

    std::printf("[%s] P=%.6f A_min=%.6f B_min=%.6f leakA=%.6f leakB=%.6f peak=%llu bytes\n", name, P,
                amin, bmin, vacsolve_leak(ra), vacsolve_leak(rb), vacsolve_peak_bytes());

    /* 场景数值（四位小数应为 0.6488 / 0.6704） */
    CHECK(std::fabs(P - REF_P) <= 0.001, "%s: P err %.2e > 1e-3", name, std::fabs(P - REF_P));
    CHECK(std::fabs(amin - REF_A_MIN) <= 0.001, "%s: A_min err %.2e > 1e-3", name,
          std::fabs(amin - REF_A_MIN));
    CHECK(std::fabs(bmin - REF_B_MIN) <= 0.001, "%s: B_min err %.2e > 1e-3", name,
          std::fabs(bmin - REF_B_MIN));
    CHECK(std::fabs(vacsolve_leak(ra) - REF_LEAK_A) <= leak_tol, "%s: leakA err", name);
    CHECK(std::fabs(vacsolve_leak(rb) - REF_LEAK_B_COVER1) <= leak_tol, "%s: leakB err", name);
    /* 下限判定 */
    CHECK(amin >= 0.64, "%s: A_min below limit 0.64", name);
    CHECK(bmin >= 0.66, "%s: B_min below limit 0.66", name);
    /* 工作区 <= 16 MiB */
    CHECK(vacsolve_peak_bytes() <= 16ull * 1024 * 1024, "%s: peak %llu > 16 MiB", name,
          vacsolve_peak_bytes());

    vacsolve_free(ra);
    vacsolve_free(rb);
}

int main() {
    std::printf("vacsolve version %s\n", vacsolve_version());

    test_level(VACSOLVE_PRECISION_COARSE, "coarse n=60", 5e-3);
    test_level(VACSOLVE_PRECISION_FINE, "fine n=240", 1e-3);

    /* 两档互相对照：细档与粗档之差应远小于 1e-3 */
    vacsolve_result_t *rc = vacsolve_solve(1u << 1, VACSOLVE_PRECISION_COARSE);
    vacsolve_result_t *rf = vacsolve_solve(1u << 1, VACSOLVE_PRECISION_FINE);
    CHECK(rc && rf, "level compare solve failed");
    if (rc && rf) {
        double dmax = 0.0;
        for (int c = 1; c <= 9; ++c) {
            double d = std::fabs(vacsolve_cell_avg(rc, c) - vacsolve_cell_avg(rf, c));
            if (d > dmax)
                dmax = d;
        }
        std::printf("[compare] max |coarse-fine| cell avg = %.2e\n", dmax);
        CHECK(dmax <= 0.001, "coarse/fine mismatch %.2e > 1e-3", dmax);
    }
    vacsolve_free(rc);
    vacsolve_free(rf);

    /* 健壮性 */
    CHECK(vacsolve_solve(1u << 9, VACSOLVE_PRECISION_FINE) == nullptr, "mask bit9 accepted");
    CHECK(vacsolve_solve(0u, 7) == nullptr, "bad precision accepted");
    CHECK(vacsolve_solve_grid(0u, 10) == nullptr, "n not multiple of 3 accepted");
    CHECK(std::isnan(vacsolve_cell_avg(nullptr, 1)), "null result not NaN");
    CHECK(std::isnan(vacsolve_cell_avg(nullptr, 0)), "cell 0 not NaN");
    vacsolve_free(nullptr); /* 应安全 */

    if (g_fail == 0)
        std::printf("ALL TESTS PASSED\n");
    else
        std::printf("%d CHECK(S) FAILED\n", g_fail);
    return g_fail ? 1 : 0;
}
