/*
 * vacsolve 实现：五点差分 + Jacobi 预处理共轭梯度（矩阵自由，内存 O(n^2)）。
 *
 * 离散：节点 (i,j)，i,j = 0..n，h = 1/n。内部节点为未知量，边界节点 w = 1。
 * k 在格间界线上取相邻格 k 值的平均（与梯形积分一致的集中处理）。
 * 格平均值用二维梯形公式（含边界节点），泄漏系数 c = sum_{空格} 36 * 格积分。
 */
#include "vacsolve.h"

#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdlib>
#include <new>
#include <vector>

#define VACSOLVE_VERSION "1.0.0"

namespace {

/* ---- 工作区内存统计（16 MiB 限制核查用） ---- */
std::atomic<unsigned long long> g_cur_bytes{0};
std::atomic<unsigned long long> g_peak_bytes{0};

void track_alloc(std::size_t bytes) {
    unsigned long long cur = g_cur_bytes.fetch_add(bytes) + bytes;
    unsigned long long peak = g_peak_bytes.load();
    while (cur > peak && !g_peak_bytes.compare_exchange_weak(peak, cur)) {
    }
}
void track_free(std::size_t bytes) { g_cur_bytes.fetch_sub(bytes); }

template <typename T> struct CountingAllocator {
    using value_type = T;
    CountingAllocator() = default;
    template <typename U> CountingAllocator(const CountingAllocator<U> &) {}
    T *allocate(std::size_t n) {
        std::size_t bytes = n * sizeof(T);
        T *ptr = static_cast<T *>(std::malloc(bytes ? bytes : 1));
        if (!ptr)
            throw std::bad_alloc();
        track_alloc(bytes);
        return ptr;
    }
    void deallocate(T *p, std::size_t n) {
        track_free(n * sizeof(T));
        std::free(p);
    }
};
template <typename T, typename U>
bool operator==(const CountingAllocator<T> &, const CountingAllocator<U> &) { return true; }
template <typename T, typename U>
bool operator!=(const CountingAllocator<T> &, const CountingAllocator<U> &) { return false; }

using Vec = std::vector<double, CountingAllocator<double>>;

const int kGridN[] = {60, 240}; /* 粗档 / 细档 */

struct Grid {
    int n;
    double h;
    Vec diag; /* 算子对角元 4/h^2 + k（仅内部节点有意义） */
    explicit Grid(int n_) : n(n_), h(1.0 / n_), diag() {}
};

/* 由 open_mask 装配对角元；k 在节点处取相邻格平均。 */
void assemble(Grid &g, unsigned int mask) {
    const int n = g.n, N = n + 1, m = n / 3;
    const double ih2 = 1.0 / (g.h * g.h);
    g.diag.assign(static_cast<std::size_t>(N) * N, 0.0);
    for (int i = 1; i < n; ++i) {
        for (int j = 1; j < n; ++j) {
            double ks = 0.0;
            int cnt = 0;
            for (int di = -1; di <= 0; ++di)
                for (int dj = -1; dj <= 0; ++dj) {
                    int ci = i + di, cj = j + dj;
                    if (ci >= 0 && ci < n && cj >= 0 && cj < n) {
                        int cell = (ci / m) * 3 + (cj / m);
                        if (mask & (1u << cell))
                            ks += VACSOLVE_OPEN_K;
                        ++cnt;
                    }
                }
            g.diag[static_cast<std::size_t>(i) * N + j] = 4.0 * ih2 + (cnt ? ks / cnt : 0.0);
        }
    }
}

/* y = A x（仅内部节点） */
void apply(const Grid &g, const Vec &x, Vec &y) {
    const int n = g.n, N = n + 1;
    const double ih2 = 1.0 / (g.h * g.h);
    for (int i = 1; i < n; ++i) {
        std::size_t row = static_cast<std::size_t>(i) * N;
        for (int j = 1; j < n; ++j) {
            std::size_t id = row + j;
            y[id] = g.diag[id] * x[id] - ih2 * (x[id - 1] + x[id + 1] + x[id - N] + x[id + N]);
        }
    }
}

/* PCG 求解 A x = b（b 为边界贡献移项后的右端），返回是否收敛。 */
bool pcg(const Grid &g, Vec &x) {
    const int n = g.n, N = n + 1;
    const double ih2 = 1.0 / (g.h * g.h);
    const std::size_t sz = static_cast<std::size_t>(N) * N;
    Vec b, r, z, p, q;
    b.assign(sz, 0.0);
    r.assign(sz, 0.0);
    z.assign(sz, 0.0);
    p.assign(sz, 0.0);
    q.assign(sz, 0.0);
    for (int i = 1; i < n; ++i)
        for (int j = 1; j < n; ++j) {
            double rhs = 0.0;
            if (i == 1)
                rhs += ih2;
            if (i == n - 1)
                rhs += ih2;
            if (j == 1)
                rhs += ih2;
            if (j == n - 1)
                rhs += ih2;
            b[static_cast<std::size_t>(i) * N + j] = rhs;
        }
    x.assign(sz, 0.0);
    apply(g, x, r);
    double rz = 0.0, bnorm = 0.0;
    for (int i = 1; i < n; ++i)
        for (int j = 1; j < n; ++j) {
            std::size_t id = static_cast<std::size_t>(i) * N + j;
            r[id] = b[id] - r[id];
            z[id] = r[id] / g.diag[id];
            p[id] = z[id];
            rz += r[id] * z[id];
            bnorm += b[id] * b[id];
        }
    bnorm = std::sqrt(bnorm);
    const double tol = 1e-10 * (bnorm > 1.0 ? bnorm : 1.0);
    for (int it = 0; it < 50000; ++it) {
        apply(g, p, q);
        double pq = 0.0;
        for (int i = 1; i < n; ++i)
            for (int j = 1; j < n; ++j) {
                std::size_t id = static_cast<std::size_t>(i) * N + j;
                pq += p[id] * q[id];
            }
        if (pq == 0.0)
            return true; /* 精确解（如全零右端） */
        double alpha = rz / pq, rnorm2 = 0.0;
        for (int i = 1; i < n; ++i)
            for (int j = 1; j < n; ++j) {
                std::size_t id = static_cast<std::size_t>(i) * N + j;
                x[id] += alpha * p[id];
                r[id] -= alpha * q[id];
                rnorm2 += r[id] * r[id];
            }
        if (std::sqrt(rnorm2) < tol)
            return true;
        double rz2 = 0.0;
        for (int i = 1; i < n; ++i)
            for (int j = 1; j < n; ++j) {
                std::size_t id = static_cast<std::size_t>(i) * N + j;
                z[id] = r[id] / g.diag[id];
                rz2 += r[id] * z[id];
            }
        double beta = rz2 / rz;
        rz = rz2;
        for (int i = 1; i < n; ++i)
            for (int j = 1; j < n; ++j) {
                std::size_t id = static_cast<std::size_t>(i) * N + j;
                p[id] = z[id] + beta * p[id];
            }
    }
    return false;
}

} /* namespace */

struct vacsolve_result {
    unsigned int mask;
    int n;
    double leak;
    double avg[VACSOLVE_NCELLS];
};

vacsolve_result_t *vacsolve_solve(unsigned int open_mask, int precision) {
    if (precision != VACSOLVE_PRECISION_COARSE && precision != VACSOLVE_PRECISION_FINE)
        return nullptr;
    return vacsolve_solve_grid(open_mask, kGridN[precision]);
}

vacsolve_result_t *vacsolve_solve_grid(unsigned int open_mask, int n) {
    if (open_mask >= (1u << VACSOLVE_NCELLS))
        return nullptr;
    if (n < 3 || n > 1200 || n % 3 != 0)
        return nullptr;
    try {
        Grid g(n);
        assemble(g, open_mask);
        Vec x;
        if (!pcg(g, x))
            return nullptr;
        vacsolve_result_t *res = static_cast<vacsolve_result_t *>(std::malloc(sizeof(vacsolve_result_t)));
        if (!res)
            return nullptr;
        track_alloc(sizeof(vacsolve_result_t));
        res->mask = open_mask;
        res->n = n;
        /* 梯形公式求各格积分（边界节点 w = 1） */
        const int N = n + 1, m = n / 3;
        const double h = g.h;
        res->leak = 0.0;
        for (int cell = 0; cell < VACSOLVE_NCELLS; ++cell) {
            int cr = cell / 3, cc = cell % 3;
            int i0 = cr * m, i1 = (cr + 1) * m, j0 = cc * m, j1 = (cc + 1) * m;
            double s = 0.0;
            for (int i = i0; i <= i1; ++i)
                for (int j = j0; j <= j1; ++j) {
                    double w = 1.0;
                    if (i == i0 || i == i1)
                        w *= 0.5;
                    if (j == j0 || j == j1)
                        w *= 0.5;
                    bool boundary = (i == 0 || i == n || j == 0 || j == n);
                    double u = boundary ? 1.0 : x[static_cast<std::size_t>(i) * N + j];
                    s += w * u;
                }
            s *= h * h; /* 格面积积分 */
            res->avg[cell] = s * 9.0;
            if (open_mask & (1u << cell))
                res->leak += VACSOLVE_OPEN_K * s;
        }
        return res;
    } catch (const std::bad_alloc &) {
        return nullptr;
    }
}

void vacsolve_free(vacsolve_result_t *res) {
    if (res) {
        track_free(sizeof(vacsolve_result_t));
        std::free(res);
    }
}

double vacsolve_cell_avg(const vacsolve_result_t *res, int cell) {
    if (!res || cell < 1 || cell > VACSOLVE_NCELLS)
        return std::nan("");
    return res->avg[cell - 1];
}

double vacsolve_leak(const vacsolve_result_t *res) {
    if (!res)
        return std::nan("");
    return res->leak;
}

double vacsolve_pump_pressure(double sum_leak) {
    return VACSOLVE_PUMP_RATE / (VACSOLVE_PUMP_RATE + sum_leak);
}

unsigned long long vacsolve_peak_bytes(void) { return g_peak_bytes.load(); }
void vacsolve_reset_peak_bytes(void) { g_peak_bytes.store(g_cur_bytes.load()); }

const char *vacsolve_version(void) { return VACSOLVE_VERSION; }
