ARG BUILD_IMAGE=python:3.13-slim-bookworm
FROM ${BUILD_IMAGE} AS build
RUN apt-get update && apt-get install -y --no-install-recommends \
    ca-certificates cmake g++ make pkg-config libcurl4-openssl-dev libprotobuf-dev protobuf-compiler libnats-dev libpq-dev \
    && rm -rf /var/lib/apt/lists/*
RUN pip install --no-cache-dir --no-deps pyarrow==26.0.1
WORKDIR /src
COPY CMakeLists.txt tzummes_team_calculation_worker/
COPY cmake tzummes_team_calculation_worker/cmake/
COPY contracts tzummes_team_calculation_worker/contracts/
COPY tools/rates.json tools/rates_to_yaff.cpp tzummes_team_calculation_worker/tools/
COPY include tzummes_team_calculation_worker/include/
COPY pv tzummes_team_calculation_worker/pv/
COPY src tzummes_team_calculation_worker/src/
RUN cmake -S tzummes_team_calculation_worker -B /build -DCMAKE_BUILD_TYPE=Release \
    -DBUILD_TESTING=OFF -DBUILD_WORKER_SERVICE=ON \
    -DARROW_ROOT="$(python -c 'from pathlib import Path; import pyarrow; print(Path(pyarrow.__file__).parent)')" \
    && cmake --build /build --parallel 3 --target cashflow-worker rates_to_yaff \
    && /build/rates_to_yaff tzummes_team_calculation_worker/tools/rates.json /build/rates.yaff

FROM debian:bookworm-slim
RUN apt-get update && apt-get install -y --no-install-recommends \
    ca-certificates libcurl4 libgomp1 libprotobuf32 libnats3.4 libpq5 libstdc++6 \
    && rm -rf /var/lib/apt/lists/*
WORKDIR /app
COPY --from=build /usr/local/lib/python3.13/site-packages/pyarrow/libarrow.so.* /usr/local/lib/
COPY --from=build /usr/local/lib/python3.13/site-packages/pyarrow/libparquet.so.* /usr/local/lib/
RUN ldconfig
COPY --from=build /build/cashflow-worker /build/rates.yaff /app/
COPY tools/rates.json /app/
USER 65532:65532
ENV OMP_DYNAMIC=false WORKER_THREADS=2
ENTRYPOINT ["/app/cashflow-worker"]
