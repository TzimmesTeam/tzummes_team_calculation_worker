package config

import (
	"fmt"
	"os"
	"strconv"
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

	AckWait           time.Duration
	MaxDeliver        int
	MaxAckPending     int
	HeartbeatInterval time.Duration
	FetchTimeout      time.Duration

	S3Endpoint     string
	S3Region       string
	S3AccessKey    string
	S3SecretKey    string
	S3UsePathStyle bool

	ShutdownTimeout time.Duration
}

func Load() (*Config, error) {
	c := &Config{
		WorkerBin:  env("WORKER_BIN", "/app/worker"),
		RatesFile:  env("RATES_FILE", "/app/rates.json"),
		NatsURL:    env("NATS_URL", "nats://nats:4222"),
		Stream:     env("NATS_STREAM", "CONTROL_PLANE"),
		ReqSubject: env("NATS_REQ_SUBJECT", "calc.cashflow.tasks"),
		ResSubject: env("NATS_RES_SUBJECT", "calc.cashflow.events"),
		Consumer:   env("NATS_CONSUMER", "cashflow-worker"),

		AckWait:           envDur("NATS_ACK_WAIT", 15*time.Minute),
		MaxDeliver:        envInt("NATS_MAX_DELIVER", 5),
		MaxAckPending:     envInt("NATS_MAX_ACK_PENDING", 1),
		HeartbeatInterval: envDur("NATS_HEARTBEAT_INTERVAL", 30*time.Second),
		FetchTimeout:      envDur("NATS_FETCH_TIMEOUT", 10*time.Second),

		S3Endpoint:     env("S3_ENDPOINT", ""),
		S3Region:       env("S3_REGION", "us-east-1"),
		S3AccessKey:    env("S3_ACCESS_KEY_ID", ""),
		S3SecretKey:    env("S3_SECRET_ACCESS_KEY", ""),
		S3UsePathStyle: env("S3_PATH_STYLE", "true") == "true",

		ShutdownTimeout: envDur("SHUTDOWN_TIMEOUT", 30*time.Second),
	}
	if c.WorkerBin == "" {
		return nil, fmt.Errorf("WORKER_BIN required")
	}
	if c.HeartbeatInterval <= 0 || c.HeartbeatInterval >= c.AckWait/3 {
		c.HeartbeatInterval = c.AckWait / 3
	}
	return c, nil
}

func env(k, def string) string {
	if v := os.Getenv(k); v != "" {
		return v
	}
	return def
}

func envInt(k string, def int) int {
	if v := os.Getenv(k); v != "" {
		if n, err := strconv.Atoi(v); err == nil && n > 0 {
			return n
		}
	}
	return def
}

func envDur(k string, def time.Duration) time.Duration {
	if v := os.Getenv(k); v != "" {
		if d, err := time.ParseDuration(v); err == nil && d > 0 {
			return d
		}
	}
	return def
}