/*
 * vacsolve - 真空吸附台 PDE 求解库
 *
 * 物理模型：单位正方形台面划分为 3x3 格（按行编号 1..9）。
 * 真空度 u 满足  -Laplace(u) + k u = 0，四边 u = P（泵口真空度）。
 * 敞开的空格 k = 36，其余格（瓷片或封板覆盖）k = 0。
 * 泵抽气量 20*(1-P) 等于所有接入台面上 k*u 的面积积分之和。
 *
 * 由于方程关于 u 线性，本库求解归一化问题（边界 w = 1），
 * 实际解 u = P * w，其中 P = 20 / (20 + sum(leak))。
 *
 * 提供两档精度（细档绝对误差 <= 0.001，单次求解工作区 <= 16 MiB）：
 *   VACSOLVE_PRECISION_COARSE  网格 n = 60
 *   VACSOLVE_PRECISION_FINE    网格 n = 240
 */
#ifndef VACSOLVE_H
#define VACSOLVE_H

#ifdef __cplusplus
extern "C" {
#endif

#define VACSOLVE_PRECISION_COARSE 0
#define VACSOLVE_PRECISION_FINE 1

#define VACSOLVE_NCELLS 9
#define VACSOLVE_OPEN_K 36.0
#define VACSOLVE_PUMP_RATE 20.0

typedef struct vacsolve_result vacsolve_result_t;

/*
 * 求解一个台面的归一化问题。
 * open_mask: 第 i 位 (i = 0..8) 置 1 表示第 i+1 格敞开（k=36），否则 k=0。
 * precision: VACSOLVE_PRECISION_COARSE 或 VACSOLVE_PRECISION_FINE。
 * 失败（参数非法 / 内存不足）返回 NULL。
 */
vacsolve_result_t *vacsolve_solve(unsigned int open_mask, int precision);

/* 高级接口：显式指定网格 n（需为 3 的倍数，3 <= n <= 1200），用于离线参考值生成。 */
vacsolve_result_t *vacsolve_solve_grid(unsigned int open_mask, int n);

void vacsolve_free(vacsolve_result_t *res);

/* 第 cell 格（1..9）的归一化平均真空度（边界为 1）。参数非法返回 NaN。 */
double vacsolve_cell_avg(const vacsolve_result_t *res, int cell);

/* 台面泄漏系数 c = integral(k * w) dA（边界 w = 1）。 */
double vacsolve_leak(const vacsolve_result_t *res);

/* 泵口真空度：P = 20 / (20 + sum_leak)，sum_leak 为所有接入台面泄漏系数之和。 */
double vacsolve_pump_pressure(double sum_leak);

/* 进程内求解工作区内存峰值（字节），用于 16 MiB 限制核查。 */
unsigned long long vacsolve_peak_bytes(void);
void vacsolve_reset_peak_bytes(void);

const char *vacsolve_version(void);

#ifdef __cplusplus
}
#endif

#endif /* VACSOLVE_H */
