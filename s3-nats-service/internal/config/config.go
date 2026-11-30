package config

import (
	"fmt"
	"os"
	"time"
)

type Config struct {
	WorkerBin string
	RatesFile string

	NatsURL    string
	Stream     string
	ReqSubject string
	ResSubject string
	Consumer   string

	S3Endpoint     string
	S3Region       string
	S3AccessKey    string
	S3SecretKey    string
	S3UsePathStyle bool

	ShutdownTimeout time.Duration
}

func Load() (*Config, error) {
	c := &Config{
		WorkerBin:       env("WORKER_BIN", "/app/worker"),
		RatesFile:       env("RATES_FILE", "/app/rates.json"),
		NatsURL:         env("NATS_URL", "nats://nats:4222"),
		Stream:          env("NATS_STREAM", "CALC"),
		ReqSubject:      env("NATS_REQ_SUBJECT", "calculation.cashflow.requests"),
		ResSubject:      env("NATS_RES_SUBJECT", "calculation.cashflow.completed"),
		Consumer:        env("NATS_CONSUMER", "calc-service"),
		S3Endpoint:      env("S3_ENDPOINT", ""),
		S3Region:        env("S3_REGION", "us-east-1"),
		S3AccessKey:     env("S3_ACCESS_KEY_ID", ""),
		S3SecretKey:     env("S3_SECRET_ACCESS_KEY", ""),
		S3UsePathStyle:  env("S3_PATH_STYLE", "true") == "true",
		ShutdownTimeout: 30 * time.Second,
	}
	if c.WorkerBin == "" {
		return nil, fmt.Errorf("WORKER_BIN required")
	}
	return c, nil
}

func env(k, def string) string {
	if v := os.Getenv(k); v != "" {
		return v
	}
	return def
}
