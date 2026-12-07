package jetstream

import (
	"context"
	"encoding/json"
	"fmt"
	"log/slog"
	"strings"
	"time"

	"github.com/nats-io/nats.go"
	"github.com/nats-io/nats.go/jetstream"
)

type Tuning struct {
	AckWait       time.Duration
	MaxDeliver    int
	MaxAckPending int
}

type Service struct {
	nc     *nats.Conn
	js     jetstream.JetStream
	con    jetstream.Consumer
	stream string
	cfg    jetstream.ConsumerConfig
	resSub string
	log    *slog.Logger
}

func streamConfig(name, reqSubject string) jetstream.StreamConfig {
	prefix, _, found := strings.Cut(reqSubject, ".")
	if !found || prefix == "" {
		prefix = "calc"
	}
	return jetstream.StreamConfig{
		Name:       name,
		Subjects:   []string{prefix + ".>"},
		Retention:  jetstream.WorkQueuePolicy,
		Storage:    jetstream.FileStorage,
		Duplicates: 10 * time.Minute,
	}
}

func New(ctx context.Context, url, stream, reqSubject, resSubject, consumerName string, tuning Tuning, log *slog.Logger) (*Service, error) {
	nc, err := nats.Connect(url, nats.MaxReconnects(-1), nats.ReconnectWait(2*time.Second))
	if err != nil {
		return nil, fmt.Errorf("nats connect: %w", err)
	}
	js, err := jetstream.New(nc)
	if err != nil {
		nc.Close()
		return nil, err
	}

	if _, err := js.CreateOrUpdateStream(ctx, streamConfig(stream, reqSubject)); err != nil {
		nc.Close()
		return nil, fmt.Errorf("create stream %q: %w "+
			"(retention/subjects must match control-plane; if an old stream with Limits retention exists, "+
			"delete it once: nats stream rm %s -f)", stream, err, stream)
	}

	if tuning.AckWait <= 0 {
		tuning.AckWait = 15 * time.Minute
	}
	if tuning.MaxDeliver <= 0 {
		tuning.MaxDeliver = 5
	}
	if tuning.MaxAckPending <= 0 {
		tuning.MaxAckPending = 1
	}

	cfg := jetstream.ConsumerConfig{
		Durable:       consumerName,
		Name:          consumerName,
		AckPolicy:     jetstream.AckExplicitPolicy,
		DeliverPolicy: jetstream.DeliverAllPolicy,
		FilterSubject: reqSubject,
		AckWait:       tuning.AckWait,
		MaxDeliver:    tuning.MaxDeliver,
		MaxAckPending: tuning.MaxAckPending,
	}

	con, err := js.CreateOrUpdateConsumer(ctx, stream, cfg)
	if err != nil {
		log.Warn("consumer update failed, recreating", "err", err)
		_ = js.DeleteConsumer(ctx, stream, consumerName)
		con, err = js.CreateConsumer(ctx, stream, cfg)
		if err != nil {
			nc.Close()
			return nil, fmt.Errorf("create consumer: %w", err)
		}
	}

	return &Service{nc: nc, js: js, con: con, stream: stream, cfg: cfg, resSub: resSubject, log: log}, nil
}

func (s *Service) Recreate(ctx context.Context) error {
	if _, err := s.js.CreateOrUpdateStream(ctx, streamConfig(s.stream, s.cfg.FilterSubject)); err != nil {
		return err
	}
	_ = s.js.DeleteConsumer(ctx, s.stream, s.cfg.Durable)
	con, err := s.js.CreateConsumer(ctx, s.stream, s.cfg)
	if err != nil {
		return err
	}
	s.con = con
	return nil
}

func (s *Service) FetchOne(ctx context.Context, timeout time.Duration) (jetstream.Msg, error) {
	batch, err := s.con.Fetch(1, jetstream.FetchMaxWait(timeout))
	if err != nil {
		return nil, err
	}
	for m := range batch.Messages() {
		return m, nil
	}
	if err := batch.Error(); err != nil {
		if strings.Contains(strings.ToLower(err.Error()), "no messages") {
			return nil, nil
		}
		return nil, err
	}
	return nil, nil
}

func (s *Service) PublishResult(ctx context.Context, payload any) error {
	b, err := json.Marshal(payload)
	if err != nil {
		return err
	}
	_, err = s.js.Publish(ctx, s.resSub, b)
	return err
}

func (s *Service) Close() {
	if s.nc != nil {
		s.nc.Close()
	}
}


func Heartbeat(ctx context.Context, msg jetstream.Msg, interval time.Duration) func() {
	if interval <= 0 {
		interval = 30 * time.Second
	}
	done := make(chan struct{})
	go func() {
		t := time.NewTicker(interval)
		defer t.Stop()
		for {
			select {
			case <-done:
				return
			case <-ctx.Done():
				return
			case <-t.C:
				_ = msg.InProgress()
			}
		}
	}()
	return func() { close(done) }
}