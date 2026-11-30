package pipeline

import (
	"context"
	"encoding/json"
	"fmt"
	"log/slog"
	"strings"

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
		log.Error("bad task json; acking to drop", "err", err)
		_ = msg.Ack()
		return
	}
	if task.Stage != "" && task.Stage != "cashflow" {
		log.Warn("unexpected stage; acking", "stage", task.Stage)
		_ = msg.Ack()
		return
	}

	res := contract.Result{
		TaskID: task.TaskID, RunID: task.RunID, BatchID: task.BatchID,
		SnapshotID: task.SnapshotID, Stage: task.Stage, PortfolioID: task.PortfolioID,
	}

	// 1. deal_ids (опциональный фильтр)
	var allow map[int64]bool
	if task.DealIDsLink != "" {
		idsData, err := d.S3.GetDownload(ctx, task.DealIDsLink, "")
		if err != nil {
			fail(ctx, d, msg, &res, log, "download deal_ids", err)
			return
		}
		allow, err = parquetio.ReadDealIDs(idsData)
		if err != nil {
			fail(ctx, d, msg, &res, log, "read deal_ids", err)
			return
		}
	}

	// 2. source parquet
	srcData, err := d.S3.GetDownload(ctx, task.SourceURI, task.SourceVersionID)
	if err != nil {
		fail(ctx, d, msg, &res, log, "download source", err)
		return
	}
	deals, err := parquetio.ReadDeals(srcData, allow)
	if err != nil {
		fail(ctx, d, msg, &res, log, "read source parquet", err)
		return
	}
	res.DealsIn = len(deals)

	if len(deals) == 0 {
		// пустой результат — всё равно кладём пустой ndjson и ack
		outURI := strings.TrimRight(task.OutputPrefix, "/") + "/cashflows.ndjson"
		if err := d.S3.PutObject(ctx, outURI, []byte{}); err != nil {
			fail(ctx, d, msg, &res, log, "put empty result", err)
			return
		}
		res.OutputURI = outURI
		res.Status = "ok"
		publishAndAck(ctx, d, msg, &res, log)
		return
	}

	// 3. строки для воркера
	lines := make([]string, 0, len(deals))
	for _, dl := range deals {
		lines = append(lines, dl.Line())
	}

	// 4. запуск воркера
	ndjson, err := d.Worker.Run(ctx, lines)
	if err != nil {
		fail(ctx, d, msg, &res, log, "worker", err)
		return
	}

	// 5. загрузка результата
	outURI := strings.TrimRight(task.OutputPrefix, "/") + "/cashflows.ndjson"
	if err := d.S3.PutObject(ctx, outURI, ndjson); err != nil {
		fail(ctx, d, msg, &res, log, "upload result", err)
		return
	}
	res.OutputURI = outURI
	res.DealsCalculated = countLines(ndjson)
	res.Status = "ok"

	publishAndAck(ctx, d, msg, &res, log)
}

func fail(ctx context.Context, d *Deps, msg jetstream.Msg, res *contract.Result, log *slog.Logger, step string, err error) {
	log.Error("task failed", "task_id", res.TaskID, "step", step, "err", err)
	res.Status = "failed"
	res.Error = fmt.Sprintf("%s: %v", step, err)
	_ = d.Jet.PublishResult(ctx, res)
	_ = msg.Nak() // вернётся в очередь → DLQ после MaxDeliver
}

func publishAndAck(ctx context.Context, d *Deps, msg jetstream.Msg, res *contract.Result, log *slog.Logger) {
	if err := d.Jet.PublishResult(ctx, res); err != nil {
		log.Error("publish result failed; nak", "err", err)
		_ = msg.Nak()
		return
	}
	_ = msg.Ack()
	log.Info("task completed", "task_id", res.TaskID, "deals_in", res.DealsIn, "calculated", res.DealsCalculated)
}

func countLines(b []byte) int {
	if len(b) == 0 {
		return 0
	}
	return strings.Count(string(b), "\n")
}
