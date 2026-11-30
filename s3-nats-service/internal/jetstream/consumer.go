package jetstream

import (
	"context"
	"encoding/json"
	"fmt"
	"log/slog"
	"time"

	"github.com/nats-io/nats.go"
	"github.com/nats-io/nats.go/jetstream"
)

type Service struct {
	nc     *nats.Conn
	js     jetstream.JetStream
	con    jetstream.Consumer
	resSub string
	log    *slog.Logger
}

func New(ctx context.Context, url, stream, reqSubject, resSubject, consumerName string, log *slog.Logger) (*Service, error) {
	nc, err := nats.Connect(url, nats.MaxReconnects(-1), nats.ReconnectWait(2*time.Second))
	if err != nil {
		return nil, err
	}
	js, err := jetstream.New(nc)
	if err != nil {
		nc.Close()
		return nil, err
	}
	_, _ = js.CreateOrUpdateStream(ctx, jetstream.StreamConfig{
		Name:     stream,
		Subjects: []string{reqSubject, resSubject},
	})
	con, err := js.CreateOrUpdateConsumer(ctx, stream, jetstream.ConsumerConfig{
		Name:          consumerName,
		AckPolicy:     jetstream.AckExplicitPolicy,
		DeliverPolicy: jetstream.DeliverNewPolicy,
		MaxAckPending: 1000,
	})
	if err != nil {
		nc.Close()
		return nil, err
	}
	return &Service{nc: nc, js: js, con: con, resSub: resSubject, log: log}, nil
}

// FetchOne берёт одно сообщение (long-poll). Возвращает jetstream.Msg.
func (s *Service) FetchOne(ctx context.Context, timeout time.Duration) (jetstream.Msg, error) {
	batch, err := s.con.Fetch(1, jetstream.FetchMaxWait(timeout))
	if err != nil {
		return nil, err
	}
	for m := range batch.Messages() {
		return m, nil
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

var _ = fmt.Sprintf
