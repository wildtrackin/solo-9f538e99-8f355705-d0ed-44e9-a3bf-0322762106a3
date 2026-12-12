#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
真空吸附台调度服务

两台吸附台（A/甲、B/乙）共用一台真空泵，共享 3 块封板（每块盖一个空格）。
装夹工通过 API 提交空闲台上放置瓷片的格号与吸附下限，服务用最少封板接入新台，
使所有接入台的瓷片格平均真空度都达到各自台面的下限；并列任选，无解则保持原状。
卸料时断开该台并归还封板。并发操作由全局锁串行化（等效于串行）。

物理模型（见 solver/include/vacsolve.h）：
  -Δu + k u = 0，四边 u = P；空格 k=36，其余 k=0；
  泵抽气量 20(1-P) = 各接入台 k*u 面积积分之和。

HTTP API（JSON）：
  GET  /api/state                 封板位置、各台瓷片格最低均值、泵口真空度 P
  POST /api/connect    {"table":"A","ceramic_cells":[1,3,...],"limit":0.64}
  POST /api/disconnect {"table":"A"}
  POST /api/reset                 恢复初始（两台断开、3 块封板在库）
  GET  /healthz
"""

import ctypes
import json
import os
import threading
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from itertools import combinations

CELLS = tuple(range(1, 10))          # 格号 1..9（按行）
TOTAL_PLATES = 3                     # 共享封板总数
PUMP_RATE = 20.0                     # 抽气量系数：Q = 20*(1-P)
FEAS_EPS = 1e-9                      # 下限判定容差

LIB_PATH = os.environ.get(
    "VACSOLVE_LIB",
    os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "solver", "build", "libvacsolve.so"),
)


class Solver:
    """vacsolve C 库的 ctypes 封装，按 (掩码, 精度) 缓存结果。"""

    COARSE, FINE = 0, 1

    def __init__(self, path):
        lib = ctypes.CDLL(path)
        lib.vacsolve_solve.restype = ctypes.c_void_p
        lib.vacsolve_solve.argtypes = [ctypes.c_uint, ctypes.c_int]
        lib.vacsolve_cell_avg.restype = ctypes.c_double
        lib.vacsolve_cell_avg.argtypes = [ctypes.c_void_p, ctypes.c_int]
        lib.vacsolve_leak.restype = ctypes.c_double
        lib.vacsolve_leak.argtypes = [ctypes.c_void_p]
        lib.vacsolve_free.argtypes = [ctypes.c_void_p]
        self._lib = lib
        self._cache = {}

    def solve(self, mask, precision):
        """返回 (leak, avgs)，avgs[i] 为第 i+1 格的归一化平均真空度。"""
        key = (mask, precision)
        hit = self._cache.get(key)
        if hit is not None:
            return hit
        handle = self._lib.vacsolve_solve(mask, precision)
        if not handle:
            raise RuntimeError("vacsolve_solve failed (mask=%d, precision=%d)" % key)
        try:
            leak = self._lib.vacsolve_leak(handle)
            avgs = tuple(self._lib.vacsolve_cell_avg(handle, c) for c in CELLS)
        finally:
            self._lib.vacsolve_free(handle)
        result = (leak, avgs)
        self._cache[key] = result
        return result


def mask_of(open_cells):
    m = 0
    for c in open_cells:
        m |= 1 << (c - 1)
    return m


class Facility:
    """两台吸附台 + 封板库的状态机。所有变更操作在锁内串行执行。"""

    def __init__(self, solver):
        self.solver = solver
        self.lock = threading.RLock()
        # table -> None 或 dict(ceramic=frozenset, limit=float, plates=tuple, open=frozenset,
        #                       leak=float, min_w=float|None)
        self.tables = {"A": None, "B": None}

    # ---- 派生量 ----
    def _sum_leak(self):
        return sum(t["leak"] for t in self.tables.values() if t)

    def _pressure(self):
        return PUMP_RATE / (PUMP_RATE + self._sum_leak())

    def _plates_used(self):
        return sum(len(t["plates"]) for t in self.tables.values() if t)

    @staticmethod
    def _min_w(avgs, ceramic):
        vals = [avgs[c - 1] for c in ceramic]
        return min(vals) if vals else None

    # ---- 查询 ----
    def state(self):
        with self.lock:
            P = self._pressure()
            tables = {}
            for name, t in self.tables.items():
                if t is None:
                    tables[name] = {"connected": False}
                else:
                    tables[name] = {
                        "connected": True,
                        "ceramic_cells": sorted(t["ceramic"]),
                        "limit": t["limit"],
                        "plates": sorted(t["plates"]),
                        "open_cells": sorted(t["open"]),
                        "min_avg": None if t["min_w"] is None else round(P * t["min_w"], 6),
                    }
            return {
                "P": round(P, 6),
                "plates_total": TOTAL_PLATES,
                "plates_available": TOTAL_PLATES - self._plates_used(),
                "plate_positions": {
                    name: (sorted(t["plates"]) if t else []) for name, t in self.tables.items()
                },
                "tables": tables,
            }

    # ---- 接入新台 ----
    def connect(self, table, ceramic, limit):
        with self.lock:
            if table not in self.tables:
                return 400, {"ok": False, "error": "unknown table %r (expect 'A' or 'B')" % table}
            if self.tables[table] is not None:
                return 409, {"ok": False, "error": "table %s already connected" % table}
            ceramic = frozenset(ceramic)
            if not ceramic.issubset(set(CELLS)):
                return 400, {"ok": False, "error": "ceramic_cells must be within 1..9"}
            if not (0.0 <= limit <= 1.0):
                return 400, {"ok": False, "error": "limit must be in [0,1]"}

            other_name = "B" if table == "A" else "A"
            other = self.tables[other_name]
            other_leak = other["leak"] if other else 0.0
            avail = TOTAL_PLATES - self._plates_used()

            empty = sorted(set(CELLS) - ceramic)
            max_cover = min(avail, len(empty))

            def evaluate(open_cells, precision):
                leak, avgs = self.solver.solve(mask_of(open_cells), precision)
                P = PUMP_RATE / (PUMP_RATE + other_leak + leak)
                min_w = self._min_w(avgs, ceramic)
                margin = float("inf") if min_w is None else P * min_w - limit
                if other is not None and other["min_w"] is not None:
                    margin = min(margin, P * other["min_w"] - other["limit"])
                return leak, avgs, P, min_w, margin

            # 按封板数递增枚举空格子集；同数量内按粗档裕量排序以加速，细档判定为准。
            for n_plates in range(0, max_cover + 1):
                candidates = list(combinations(empty, n_plates))
                def coarse_margin(sub):
                    return evaluate(set(empty) - set(sub), Solver.COARSE)[4]
                candidates.sort(key=coarse_margin, reverse=True)
                for sub in candidates:
                    open_cells = frozenset(empty) - frozenset(sub)
                    leak, avgs, P, min_w, margin = evaluate(open_cells, Solver.FINE)
                    if margin >= -FEAS_EPS:
                        record = {
                            "ceramic": ceramic,
                            "limit": limit,
                            "plates": tuple(sorted(sub)),
                            "open": open_cells,
                            "leak": leak,
                            "min_w": min_w,
                        }
                        self.tables[table] = record
                        return 200, {
                            "ok": True,
                            "table": table,
                            "plates_used": sorted(sub),
                            "state": self.state(),
                        }
            # 无解：保持原状
            return 200, {
                "ok": False,
                "error": "infeasible: no plate layout within %d plate(s) meets all limits" % avail,
                "state": self.state(),
            }

    # ---- 卸料断开 ----
    def disconnect(self, table):
        with self.lock:
            if table not in self.tables:
                return 400, {"ok": False, "error": "unknown table %r" % table}
            if self.tables[table] is None:
                return 409, {"ok": False, "error": "table %s not connected" % table}
            released = sorted(self.tables[table]["plates"])
            self.tables[table] = None
            return 200, {"ok": True, "plates_released": released, "state": self.state()}

    def reset(self):
        with self.lock:
            self.tables = {"A": None, "B": None}
            return 200, {"ok": True, "state": self.state()}


class Handler(BaseHTTPRequestHandler):
    facility = None  # 由 main() 注入
    server_version = "VacuumChuck/1.0"

    def log_message(self, fmt, *args):
        pass  # 静默访问日志

    def _send(self, code, obj):
        body = json.dumps(obj, ensure_ascii=False).encode("utf-8")
        self.send_response(code)
        self.send_header("Content-Type", "application/json; charset=utf-8")
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def _read_json(self):
        try:
            length = int(self.headers.get("Content-Length", "0"))
        except ValueError:
            return None
        try:
            return json.loads(self.rfile.read(length) or b"{}")
        except (ValueError, UnicodeDecodeError):
            return None

    def do_GET(self):
        if self.path == "/api/state":
            self._send(200, self.facility.state())
        elif self.path == "/healthz":
            self._send(200, {"ok": True})
        else:
            self._send(404, {"ok": False, "error": "not found"})

    def do_POST(self):
        body = self._read_json()
        if body is None:
            self._send(400, {"ok": False, "error": "invalid JSON body"})
            return
        if self.path == "/api/connect":
            table = body.get("table")
            ceramic = body.get("ceramic_cells")
            limit = body.get("limit")
            if not isinstance(table, str) or not isinstance(ceramic, list) or limit is None:
                self._send(400, {"ok": False, "error": "need table, ceramic_cells[], limit"})
                return
            if not all(isinstance(c, int) and not isinstance(c, bool) for c in ceramic):
                self._send(400, {"ok": False, "error": "ceramic_cells must be integers 1..9"})
                return
            try:
                limit = float(limit)
            except (TypeError, ValueError):
                self._send(400, {"ok": False, "error": "limit must be a number in [0,1]"})
                return
            try:
                code, resp = self.facility.connect(table, ceramic, limit)
            except Exception as exc:  # 求解器异常等
                self._send(500, {"ok": False, "error": "internal: %s" % exc})
                return
            self._send(code, resp)
        elif self.path == "/api/disconnect":
            code, resp = self.facility.disconnect(body.get("table"))
            self._send(code, resp)
        elif self.path == "/api/reset":
            code, resp = self.facility.reset()
            self._send(code, resp)
        else:
            self._send(404, {"ok": False, "error": "not found"})


def main():
    port = int(os.environ.get("PORT", "8000"))
    solver = Solver(LIB_PATH)
    Handler.facility = Facility(solver)
    httpd = ThreadingHTTPServer(("0.0.0.0", port), Handler)
    print("vacuum chuck service listening on :%d (lib=%s)" % (port, LIB_PATH), flush=True)
    httpd.serve_forever()


if __name__ == "__main__":
    main()
