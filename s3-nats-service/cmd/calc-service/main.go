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
	jet, err := jetstream.New(ctx, cfg.NatsURL, cfg.Stream, cfg.ReqSubject, cfg.ResSubject, cfg.Consumer, log)
	if err != nil {
		log.Error("jetstream init", "err", err)
		os.Exit(1)
	}
	defer jet.Close()

	deps := &pipeline.Deps{
		S3:     s3c,
		Worker: worker.New(cfg.WorkerBin, cfg.RatesFile),
		Jet:    jet,
		Log:    log,
	}

	log.Info("service started", "stream", cfg.Stream, "subject", cfg.ReqSubject)

	for ctx.Err() == nil {
		msg, err := jet.FetchOne(ctx, 10*time.Second)
		if err != nil {
			if ctx.Err() != nil {
				break
			}
			log.Error("fetch", "err", err)
			if rerr := jet.Recreate(ctx); rerr != nil {
				log.Error("recreate consumer", "err", rerr)
			}
			time.Sleep(2 * time.Second)
			continue
		}
		if msg == nil {
			continue
		}
		pipeline.Process(ctx, deps, msg)
	}

	log.Info("service stopped")
}
