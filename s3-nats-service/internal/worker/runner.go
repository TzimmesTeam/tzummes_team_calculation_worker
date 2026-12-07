package worker

import (
	"bufio"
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
	Error  string `json:"error"`
}

type cappedBuffer struct {
	buf   bytes.Buffer
	limit int
}

func (c *cappedBuffer) Write(p []byte) (int, error) {
	if room := c.limit - c.buf.Len(); room > 0 {
		if len(p) > room {
			p = p[:room]
		}
		c.buf.Write(p)
	}
	return len(p), nil
}

func (c *cappedBuffer) String() string { return c.buf.String() }

func (r *Runner) Run(ctx context.Context, lines []string) ([]Result, error) {
	cmd := exec.CommandContext(ctx, r.bin)
	cmd.Dir = r.rates
	cmd.Stdin = strings.NewReader(strings.Join(lines, "\n") + "\n")

	stderr := &cappedBuffer{limit: 64 << 10}
	cmd.Stderr = stderr

	stdout, err := cmd.StdoutPipe()
	if err != nil {
		return nil, fmt.Errorf("worker stdout pipe: %w", err)
	}
	if err := cmd.Start(); err != nil {
		return nil, fmt.Errorf("worker start: %w", err)
	}

	results := make([]Result, 0, len(lines))
	dec := json.NewDecoder(bufio.NewReaderSize(stdout, 1<<20))
	for {
		var res Result
		if err := dec.Decode(&res); err == io.EOF {
			break
		} else if err != nil {
			_ = cmd.Process.Kill()
			_ = cmd.Wait()
			return nil, fmt.Errorf("worker stdout parse: %w (stderr: %s)", err, stderr.String())
		}
		results = append(results, res)
	}

	if err := cmd.Wait(); err != nil {
		return nil, fmt.Errorf("worker run: %w (stderr: %s)", err, stderr.String())
	}

	var failed []string
	for _, res := range results {
		if res.Status != "ok" {
			msg := res.Error
			if msg == "" {
				msg = "status=" + res.Status
			}
			failed = append(failed, fmt.Sprintf("deal_id=%d: %s", res.DealID, msg))
		}
	}
	if len(failed) > 0 {
		const show = 5
		head := failed
		if len(head) > show {
			head = head[:show]
		}
		return nil, fmt.Errorf("worker reported %d failed deal(s) of %d: %s",
			len(failed), len(results), strings.Join(head, "; "))
	}

	if len(results) != len(lines) {
		return nil, fmt.Errorf("worker returned %d results for %d deals: incomplete batch",
			len(results), len(lines))
	}

	return results, nil
}