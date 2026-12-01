FROM gcc:13-bookworm AS cpp-build

RUN apt-get update && \
    apt-get install -y --no-install-recommends cmake make && \
    rm -rf /var/lib/apt/lists/*

WORKDIR /build

COPY CMakeLists.txt ./
COPY src/ ./src/

RUN mkdir -p build && cd build && \
    cmake .. -DCMAKE_BUILD_TYPE=Release && \
    make -j$(nproc) worker


FROM golang:1.26-bookworm AS go-build

WORKDIR /go-src

COPY s3-nats-service/go.mod s3-nats-service/go.sum* ./

RUN --mount=type=cache,target=/go/pkg/mod \
    --mount=type=cache,target=/root/.cache/go-build \
    go mod download

COPY s3-nats-service/ ./

RUN --mount=type=cache,target=/go/pkg/mod \
    --mount=type=cache,target=/root/.cache/go-build \
    CGO_ENABLED=0 GOOS=linux GOARCH=amd64 \
    go build -mod=readonly -trimpath -buildvcs=false \
             -ldflags="-s -w" \
             -o /out/calc-service ./cmd/calc-service

FROM debian:bookworm-slim

RUN apt-get update && \
    apt-get install -y --no-install-recommends ca-certificates && \
    rm -rf /var/lib/apt/lists/* && \
    useradd -r -s /usr/sbin/nologin appuser

WORKDIR /app

COPY --from=cpp-build /build/build/worker  /app/worker
COPY --from=go-build  /out/calc-service    /app/calc-service
COPY tools/rates.json /app/rates.json

RUN chmod +x /app/worker /app/calc-service && \
    chown -R appuser:appuser /app

USER appuser

ENV WORKER_BIN=/app/worker
ENV RATES_FILE=/app/rates.json
ENV NATS_URL=nats://nats:4222
ENV NATS_STREAM=CALC
ENV NATS_REQ_SUBJECT=calculation.cashflow.requests
ENV NATS_RES_SUBJECT=calculation.cashflow.completed
ENV NATS_CONSUMER=calc-service
ENV S3_PATH_STYLE=true

ENTRYPOINT ["/app/calc-service"]