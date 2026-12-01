package pipeline

import (
	"context"
	"encoding/json"
	"fmt"
	"log/slog"
	"strings"
	"time"

	"github.com/TzimmesTeam/s3-nats-service/internal/contract"
	"github.com/TzimmesTeam/s3-nats-service/internal/parquetio"
	"github.com/TzimmesTeam/s3-nats-service/internal/s3io"
	"github.com/TzimmesTeam/s3-nats-service/internal/worker"
	"github.com/nats-io/nats.go/jetstream"
)

type Deps struct {
	S3     *s3io.Client
	Worker *worker.Runner
	Jet    interface {
		PublishResult(ctx context.Context, payload any) error
	}
	Log *slog.Logger
}

func Process(ctx context.Context, d *Deps, msg jetstream.Msg) {
	log := d.Log
	var task contract.Task
	if err := json.Unmarshal(msg.Data(), &task); err != nil {
		log.Error("bad task json; dropping", "err", err)
		_ = msg.Term()
		return
	}
	log.Info("task received", "task_id", task.TaskID, "source_uri", task.SourceURI)

	if task.SourceURI == "" || (task.Stage != "" && task.Stage != "cashflow") {
		log.Warn("not a cashflow task; dropping", "task_id", task.TaskID)
		_ = msg.Term()
		return
	}

	var allow map[int64]bool
	if task.DealIDsLink != "" {
		idsData, err := d.S3.GetDownload(ctx, task.DealIDsLink, "")
		if err != nil {
			fail(ctx, d, msg, task.TaskID, log, "download deal_ids", err)
			return
		}
		allow, err = parquetio.ReadDealIDs(idsData)
		if err != nil {
			fail(ctx, d, msg, task.TaskID, log, "read deal_ids", err)
			return
		}
	}

	srcData, err := d.S3.GetDownload(ctx, task.SourceURI, task.SourceVersionID)
	if err != nil {
		fail(ctx, d, msg, task.TaskID, log, "download source", err)
		return
	}
	deals, err := parquetio.ReadDeals(srcData, allow)
	if err != nil {
		fail(ctx, d, msg, task.TaskID, log, "read source parquet", err)
		return
	}

	lines := make([]string, 0, len(deals))
	for _, dl := range deals {
		lines = append(lines, dl.Line())
	}

	results, err := d.Worker.Run(ctx, lines)
	if err != nil {
		fail(ctx, d, msg, task.TaskID, log, "worker", err)
		return
	}

	rows := make([]parquetio.FlowRow, 0)
	for _, r := range results {
		for _, f := range r.Flows {
			rows = append(rows, parquetio.FlowRow{
				RunID: task.RunID, BatchID: task.BatchID, TaskID: task.TaskID,
				DealID: r.DealID, Date: f.Date, Type: f.Type,
				Amount: f.Amount, BalanceAfter: f.BalanceAfter, Days: f.Days,
			})
		}
	}
	data, err := parquetio.WriteFlows(rows)
	if err != nil {
		fail(ctx, d, msg, task.TaskID, log, "write parquet", err)
		return
	}

	outURI := strings.TrimRight(task.OutputPrefix, "/") + "/result.parquet"
	if err := d.S3.PutObject(ctx, outURI, data); err != nil {
		fail(ctx, d, msg, task.TaskID, log, "upload result", err)
		return
	}

	ev := contract.Event{
		TaskID:      task.TaskID,
		Status:      "success",
		OutputLinks: []contract.OutputLink{{URI: outURI}},
	}
	if err := d.Jet.PublishResult(ctx, ev); err != nil {
		log.Error("publish event failed; nak", "err", err)
		_ = msg.NakWithDelay(5 * time.Second)
		return
	}
	_ = msg.Ack()
	log.Info("task completed", "task_id", task.TaskID, "deals_in", len(deals), "flows", len(rows), "output", outURI)
}

func fail(ctx context.Context, d *Deps, msg jetstream.Msg, taskID string, log *slog.Logger, step string, err error) {
	log.Error("task failed", "task_id", taskID, "step", step, "err", err)
	ev := contract.Event{TaskID: taskID, Status: "error", Error: fmt.Sprintf("%s: %v", step, err)}
	_ = d.Jet.PublishResult(ctx, ev)
	_ = msg.NakWithDelay(5 * time.Second)
}