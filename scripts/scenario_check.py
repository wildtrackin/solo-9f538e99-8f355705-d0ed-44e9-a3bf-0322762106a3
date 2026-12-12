#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
端到端场景验收（对运行中的服务执行）：
  1. 初始状态：两台断开、3 块封板在库、P=1
  2. 接甲（空 2 号，下限 0.64）-> 0 块封板
  3. 接乙（空 1、5 号，下限 0.66）-> 只盖乙 1 号格；两台最低均值 ≈ 0.6488 / 0.6704
  4. 查询封板位置 / 各台最低均值 / 泵口真空度 P
  5. 无解场景：瓷片 1..5、下限 0.99（空 4 格只有 3 块封板）-> 保持原状
  6. 并发：两线程同时接同一台 -> 恰一个成功；两台并发接入 -> 状态一致（等效串行）
  7. 卸料：断开乙、甲，封板归还，P 回到 1

用法: python3 scenario_check.py [base_url]
"""

import json
import sys
import threading
import urllib.request
import urllib.error

BASE = sys.argv[1] if len(sys.argv) > 1 else "http://127.0.0.1:8000"

failures = []


def req(method, path, body=None):
    data = None if body is None else json.dumps(body).encode("utf-8")
    r = urllib.request.Request(BASE + path, data=data, method=method,
                               headers={"Content-Type": "application/json"})
    try:
        with urllib.request.urlopen(r, timeout=120) as resp:
            return resp.status, json.loads(resp.read().decode("utf-8"))
    except urllib.error.HTTPError as e:
        return e.code, json.loads(e.read().decode("utf-8"))


def check(name, cond, detail=""):
    tag = "PASS" if cond else "FAIL"
    print("[%s] %s %s" % (tag, name, detail))
    if not cond:
        failures.append(name)


def approx(a, b, tol=1e-3):
    return abs(a - b) <= tol


def main():
    # 0. 复位 + 初始状态
    code, s = req("POST", "/api/reset")
    check("reset", code == 200 and s["ok"])
    code, st = req("GET", "/api/state")
    check("initial state", code == 200 and st["P"] == 1.0 and st["plates_available"] == 3
          and st["tables"]["A"]["connected"] is False and st["tables"]["B"]["connected"] is False,
          json.dumps(st))

    # 1. 接甲：瓷片为除 2 号外全部，下限 0.64
    code, r = req("POST", "/api/connect",
                  {"table": "A", "ceramic_cells": [1, 3, 4, 5, 6, 7, 8, 9], "limit": 0.64})
    check("connect A", code == 200 and r["ok"] and r["plates_used"] == [], json.dumps(r.get("plates_used")))
    amin = r["state"]["tables"]["A"]["min_avg"]
    check("A alone min_avg", approx(amin, 0.7117), "got %.6f" % amin)

    # 2. 接乙：瓷片为除 1、5 号外全部，下限 0.66 -> 应只盖乙 1 号格
    code, r = req("POST", "/api/connect",
                  {"table": "B", "ceramic_cells": [2, 3, 4, 6, 7, 8, 9], "limit": 0.66})
    st = r.get("state", {})
    check("connect B: only plate on cell 1", code == 200 and r["ok"] and r["plates_used"] == [1],
          json.dumps(r.get("plates_used")))
    check("B plate position", st.get("plate_positions", {}).get("B") == [1])
    amin = st["tables"]["A"]["min_avg"]
    bmin = st["tables"]["B"]["min_avg"]
    P = st["P"]
    check("A min_avg ~ 0.6488", approx(amin, 0.6488), "got %.6f" % amin)
    check("B min_avg ~ 0.6704", approx(bmin, 0.6704), "got %.6f" % bmin)
    check("P ~ 0.7999", approx(P, 0.7999), "got %.6f" % P)
    check("limits satisfied", amin >= 0.64 and bmin >= 0.66)

    # 3. 重复接入同一台 -> 409
    code, r = req("POST", "/api/connect", {"table": "A", "ceramic_cells": [1], "limit": 0.5})
    check("reconnect busy table -> 409", code == 409)

    # 4. 卸料乙：封板归还
    code, r = req("POST", "/api/disconnect", {"table": "B"})
    check("disconnect B returns plate", code == 200 and r["ok"] and r["plates_released"] == [1]
          and r["state"]["plates_available"] == 3)
    check("P back to A-alone", approx(r["state"]["P"], 0.8774), "got %.6f" % r["state"]["P"])

    # 5. 无解场景：乙空 6,7,8,9 四格（瓷片 1..5），下限 0.99，3 块封板不够 -> 保持原状
    code, r = req("POST", "/api/connect",
                  {"table": "B", "ceramic_cells": [1, 2, 3, 4, 5], "limit": 0.99})
    check("infeasible keeps state", code == 200 and r["ok"] is False
          and r["state"]["tables"]["B"]["connected"] is False
          and r["state"]["plates_available"] == 3, json.dumps(r.get("error")))

    # 6. 并发：两台并发接入不同台 -> 等效串行，最终都接入且封板总数不超
    req("POST", "/api/reset")
    results = {}

    def conn(tag, table, cells, limit):
        results[tag] = req("POST", "/api/connect",
                           {"table": table, "ceramic_cells": cells, "limit": limit})

    t1 = threading.Thread(target=conn, args=("a", "A", [1, 3, 4, 5, 6, 7, 8, 9], 0.64))
    t2 = threading.Thread(target=conn, args=("b", "B", [2, 3, 4, 6, 7, 8, 9], 0.66))
    t1.start(); t2.start(); t1.join(); t2.join()
    ok_all = all(v[0] == 200 and v[1]["ok"] for v in results.values())
    code, st = req("GET", "/api/state")
    plates = sum(len(p) for p in st["plate_positions"].values())
    check("concurrent connect both tables", ok_all and st["tables"]["A"]["connected"]
          and st["tables"]["B"]["connected"] and plates <= 3,
          "plates used=%d" % plates)
    # 串行等效性：无论谁先，最终两台都应满足各自下限
    check("limits after concurrency",
          st["tables"]["A"]["min_avg"] >= 0.64 and st["tables"]["B"]["min_avg"] >= 0.66,
          "A=%.6f B=%.6f" % (st["tables"]["A"]["min_avg"], st["tables"]["B"]["min_avg"]))

    # 7. 并发：两线程同时接同一台 -> 恰一个成功
    req("POST", "/api/reset")
    results = {}
    t1 = threading.Thread(target=conn, args=("a", "A", [1, 2, 3, 4, 5, 6], 0.5))
    t2 = threading.Thread(target=conn, args=("b", "A", [4, 5, 6, 7, 8, 9], 0.5))
    t1.start(); t2.start(); t1.join(); t2.join()
    oks = sum(1 for v in results.values() if v[0] == 200 and v[1]["ok"])
    conflicts = sum(1 for v in results.values() if v[0] == 409)
    check("concurrent same table: exactly one wins", oks == 1 and conflicts == 1,
          "oks=%d conflicts=%d" % (oks, conflicts))

    # 8. 全部卸料，回到初始
    req("POST", "/api/disconnect", {"table": "A"})
    code, st = req("GET", "/api/state")
    check("final idle", st["P"] == 1.0 and st["plates_available"] == 3
          and not st["tables"]["A"]["connected"] and not st["tables"]["B"]["connected"])

    print()
    if failures:
        print("FAILED: %d check(s): %s" % (len(failures), ", ".join(failures)))
        return 1
    print("ALL SCENARIO CHECKS PASSED")
    return 0


if __name__ == "__main__":
    sys.exit(main())
