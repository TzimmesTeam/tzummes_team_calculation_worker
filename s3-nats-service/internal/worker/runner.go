package worker

import (
	"bytes"
	"context"
	"encoding/json"
	"fmt"
	"io"
	"os/exec"
	"path/filepath"
	"strings"
)

type Runner struct {
	bin   string
	rates string
}

func New(bin, ratesFile string) *Runner {
	return &Runner{bin: bin, rates: filepath.Dir(ratesFile)}
}

type Flow struct {
	Date         string  `json:"date"`
	Type         string  `json:"type"`
	Amount       float64 `json:"amount"`
	BalanceAfter float64 `json:"balance_after"`
	Days         int64   `json:"days"`
}

type Result struct {
	DealID int64  `json:"deal_id"`
	Status string `json:"status"`
	Flows  []Flow `json:"flows"`
}

func (r *Runner) Run(ctx context.Context, lines []string) ([]Result, error) {
	cmd := exec.CommandContext(ctx, r.bin)
	cmd.Dir = r.rates
	cmd.Stdin = strings.NewReader(strings.Join(lines, "\n") + "\n")

	var stdout, stderr bytes.Buffer
	cmd.Stdout = &stdout
	cmd.Stderr = &stderr
	if err := cmd.Run(); err != nil {
		return nil, fmt.Errorf("worker run: %w (stderr: %s)", err, stderr.String())
	}

	var results []Result
	dec := json.NewDecoder(bytes.NewReader(stdout.Bytes()))
	for {
		var res Result
		if err := dec.Decode(&res); err == io.EOF {
			break
		} else if err != nil {
			return nil, fmt.Errorf("worker stdout parse: %w", err)
		}
		results = append(results, res)
	}
	return results, nil
}