package main

import (
	"context"
	"log/slog"
	"os"
	"os/signal"
	"syscall"
	"time"

	"github.com/TzimmesTeam/s3-nats-service/internal/config"
	"github.com/TzimmesTeam/s3-nats-service/internal/jetstream"
	"github.com/TzimmesTeam/s3-nats-service/internal/pipeline"
	"github.com/TzimmesTeam/s3-nats-service/internal/s3io"
	"github.com/TzimmesTeam/s3-nats-service/internal/worker"
)

func main() {
	log := slog.New(slog.NewJSONHandler(os.Stdout, nil))

	cfg, err := config.Load()
	if err != nil {
		log.Error("config", "err", err)
		os.Exit(1)
	}

	ctx, stop := signal.NotifyContext(context.Background(), syscall.SIGINT, syscall.SIGTERM)
	defer stop()

	s3c, err := s3io.New(ctx, cfg)
	if err != nil {
		log.Error("s3 init", "err", err)
		os.Exit(1)
	}

	jet := connect(ctx, cfg, log)
	if jet == nil {
		log.Info("service stopped before jetstream became available")
		return
	}
	defer jet.Close()

	deps := &pipeline.Deps{
		S3:     s3c,
		Worker: worker.New(cfg.WorkerBin, cfg.RatesFile),
		Jet:    jet,
		Log:    log,
	}

	log.Info("service started",
		"stream", cfg.Stream, "subject", cfg.ReqSubject,
		"ack_wait", cfg.AckWait.String(), "heartbeat", cfg.HeartbeatInterval.String())

	for ctx.Err() == nil {
		msg, err := jet.FetchOne(ctx, cfg.FetchTimeout)
		if err != nil {
			if ctx.Err() != nil {
				break
			}
			log.Error("fetch", "err", err)
			if rerr := jet.Recreate(ctx); rerr != nil {
				log.Error("recreate consumer", "err", rerr)
			}
			if !sleep(ctx, 2*time.Second) {
				break
			}
			continue
		}
		if msg == nil {
			continue
		}

		stopHB := jetstream.Heartbeat(ctx, msg, cfg.HeartbeatInterval)
		pipeline.Process(ctx, deps, msg)
		stopHB()
	}

	log.Info("service stopped")
}

func connect(ctx context.Context, cfg *config.Config, log *slog.Logger) *jetstream.Service {
	backoff := time.Second
	for ctx.Err() == nil {
		jet, err := jetstream.New(ctx, cfg.NatsURL, cfg.Stream, cfg.ReqSubject, cfg.ResSubject, cfg.Consumer,
			jetstream.Tuning{
				AckWait:       cfg.AckWait,
				MaxDeliver:    cfg.MaxDeliver,
				MaxAckPending: cfg.MaxAckPending,
			}, log)
		if err == nil {
			return jet
		}
		log.Error("jetstream init", "err", err, "retry_in", backoff.String())
		if !sleep(ctx, backoff) {
			return nil
		}
		if backoff < 30*time.Second {
			backoff *= 2
		}
	}
	return nil
}

func sleep(ctx context.Context, d time.Duration) bool {
	t := time.NewTimer(d)
	defer t.Stop()
	select {
	case <-ctx.Done():
		return false
	case <-t.C:
		return true
	}
}