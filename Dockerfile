# 真空吸附台调度服务镜像
# 阶段 1：构建 C++ 求解库并在 ASan+UBSan 下跑验收测试（两档精度对照 / 16 MiB / 场景复现）
# 阶段 2：仅保留运行所需的共享库与 Python 服务（标准库实现，无第三方依赖）

FROM gcc:12 AS build
WORKDIR /src
COPY solver/ ./solver/
RUN make -C solver -j"$(nproc)" \
    && make -C solver check

FROM python:3.11-slim
WORKDIR /app
COPY --from=build /src/solver/build/libvacsolve.so /app/lib/libvacsolve.so
COPY service/app.py /app/app.py
ENV VACSOLVE_LIB=/app/lib/libvacsolve.so \
    PORT=8000
EXPOSE 8000
HEALTHCHECK --interval=30s --timeout=3s CMD python3 -c "import urllib.request;urllib.request.urlopen('http://127.0.0.1:8000/healthz')" || exit 1
CMD ["python3", "/app/app.py"]
