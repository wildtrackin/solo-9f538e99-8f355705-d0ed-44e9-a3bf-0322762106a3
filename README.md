# 真空吸附台调度系统

两台吸附台（A/甲、B/乙）共用一台真空泵与 **3 块封板**（每块盖一个空格）。装夹工通过
API 提交空闲台上放置瓷片的格号与吸附下限；系统用**最少封板**接入新台，使所有接入台
的瓷片格平均真空度都达到各自台面的下限；并列任选，**无解则保持原状**；卸料时断开
该台并归还封板。并发操作由全局锁串行化，**等效于串行**。

## 物理模型

- 单位正方形台面均分为 3×3 格，按行编号 1～9。
- 真空度 `u` 满足 `−Δu + k u = 0`，四边 `u = P`（泵口真空度）。
- 敞开的空格 `k = 36`，其余格（瓷片或封板覆盖）`k = 0`。
- 泵抽气量 `20·(1−P)` 等于各接入台上 `k·u` 的面积积分之和。

方程关于 `u` 线性，故求解归一化问题（边界 `w = 1`）得 `u = P·w`，且每台泄漏系数
`c = ∫kw dA` 与 `P` 无关，于是

```
P = 20 / (20 + c_A + c_B)        （未接入的台不计）
```

判定：对接入台 `t`，`P · min_{瓷片格 j} w̄_j(t) ≥ limit_t`（`w̄_j` 为第 `j` 格平均）。

## 目录结构

```
solver/            C++ 求解库（机台可直连）
  include/vacsolve.h   C API（两档精度、内存峰值查询）
  src/vacsolve.cpp     五点差分 + Jacobi 预处理 CG，矩阵自由，O(n²) 内存
  tests/test_solver.cpp  ASan 验收：两档对照、细档误差≤0.001、工作区≤16MiB、场景复现
  tests/refgen.cpp       n=960 参考值生成
  Makefile / CMakeLists.txt
service/app.py     调度服务（Python 标准库，ctypes 直连 libvacsolve.so）
scripts/scenario_check.py  端到端场景验收
scripts/verify.sh  一键验收（构建→ASan 测试→起服务→场景核查）
Dockerfile         两阶段：构建+ASan 测试 → 精简运行镜像
docker-compose.yml app 服务 + verify 验收容器
evidence/          验证证据（ASan 日志、n=960 参考值、场景核查日志）
```

## 精度与资源指标（验收结论）

| 档位 | 网格 n | 单次求解工作区 | 相对 n=960 参考解的绝对误差 |
|------|--------|----------------|------------------------------|
| 粗档 | 60     | ≈ 0.2 MiB      | ≤ 6.4×10⁻⁴（格均值） |
| 细档 | 240    | ≈ 3.1 MiB      | ≤ 1.1×10⁻⁵（**≤ 0.001 达标**） |

两档均远低于 16 MiB 工作区限制；服务决策一律使用细档，粗档仅用于候选排序加速。

题目场景复现（先接甲：空 2 号、下限 0.64；再接乙：空 1、5 号、下限 0.66）：

- 甲接入：0 块封板（单台最低均值 0.7117 ≥ 0.64）。
- 乙接入：枚举封板数 0（不可行）→ 1 块，盖 1 号可行（盖 5 号会使甲降至 0.6258 < 0.64），
  **只盖乙 1 号格**；此时 `P = 0.7999`，两台最低均值 **0.6488 / 0.6704**，与题目一致。

## 构建与测试（本机）

```bash
make -C solver            # 生成 solver/build/libvacsolve.{so,a}
make -C solver check      # ASan+UBSan 验收测试（两档对照/16MiB/场景复现）
make -C solver refgen     # 生成 n=960 参考值（约 1 分钟）
scripts/verify.sh         # 一键：上述全部 + 起服务 + 端到端场景核查
```

## Docker Compose 启动

```bash
docker compose up --build        # 构建镜像（内含 ASan 测试）并启动服务于 :8000
docker compose --profile verify run --rm verify   # 容器内端到端场景验收
```

## HTTP API

| 方法 | 路径 | 说明 |
|------|------|------|
| GET  | `/api/state` | 封板位置、各台瓷片格最低均值、泵口真空度 P、封板余量 |
| POST | `/api/connect` | `{"table":"A","ceramic_cells":[1,3,4,5,6,7,8,9],"limit":0.64}` |
| POST | `/api/disconnect` | `{"table":"A"}` 卸料断开并归还封板 |
| POST | `/api/reset` | 恢复初始（两台断开、3 块封板在库） |
| GET  | `/healthz` | 健康检查 |

`connect` 成功返回所用封板格号与最新状态；无可行布局时返回 `ok:false` 且**状态不变**；
台已被占用返回 409。所有变更操作在服务端串行执行，并发请求等效于某种串行顺序。

## C 库接口（机台直连）

```c
#include "vacsolve.h"
vacsolve_result_t *r = vacsolve_solve(open_mask, VACSOLVE_PRECISION_FINE);
double leak = vacsolve_leak(r);            // c = ∫kw dA
double w5   = vacsolve_cell_avg(r, 5);     // 第 5 格归一化均值
double P    = vacsolve_pump_pressure(leakA + leakB);
vacsolve_free(r);
```

`open_mask` 第 `i` 位置 1 表示第 `i+1` 格敞开。库无线程间共享状态（内存峰值计数器
除外），多次求解可并发；服务侧已对决策加锁串行化。

## 验证证据（evidence/）

- `asan_test.log`：ASan+UBSan 下两档精度对照，细档误差 ≤ 0.001，峰值 3.1 MiB ≤ 16 MiB。
- `refgen.log`：n=960 参考解（网格收敛性：n=480→960 变化 < 3×10⁻⁶）。
- `scenario_check.log`：18 项端到端核查全部通过（场景复现 / 无解保持原状 / 并发串行等效 / 卸料归还）。
