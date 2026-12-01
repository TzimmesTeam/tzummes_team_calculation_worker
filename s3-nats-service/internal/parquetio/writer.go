package parquetio

import (
	"bytes"

	"github.com/parquet-go/parquet-go"
)

type FlowRow struct {
	RunID        string  `parquet:"run_id"`
	BatchID      string  `parquet:"batch_id"`
	TaskID       string  `parquet:"task_id"`
	DealID       int64   `parquet:"deal_id"`
	Date         string  `parquet:"date"`
	Type         string  `parquet:"type"`
	Amount       float64 `parquet:"amount"`
	BalanceAfter float64 `parquet:"balance_after"`
	Days         int64   `parquet:"days"`
}

func WriteFlows(rows []FlowRow) ([]byte, error) {
	var buf bytes.Buffer
	w := parquet.NewGenericWriter[FlowRow](&buf)
	if _, err := w.Write(rows); err != nil {
		return nil, err
	}
	if err := w.Close(); err != nil {
		return nil, err
	}
	return buf.Bytes(), nil
}