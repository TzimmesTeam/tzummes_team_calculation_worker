package main

import (
	"encoding/json"
	"fmt"
	"log"
	"os"
	"os/exec"
	"path/filepath"
	"runtime"
	"sort"
	"strconv"
	"strings"

	"github.com/xuri/excelize/v2"
)

type SeriesRate struct {
	From  string  `json:"from"`
	Value float64 `json:"value"`
}

var keyRates = []SeriesRate{
	{From: "2020-01-01", Value: 0.0625},
	{From: "2020-03-01", Value: 0.06},
	{From: "2020-05-01", Value: 0.055},
	{From: "2020-07-01", Value: 0.045},
	{From: "2020-08-01", Value: 0.0425},
	{From: "2021-04-01", Value: 0.045},
	{From: "2021-05-01", Value: 0.05},
	{From: "2021-07-01", Value: 0.055},
	{From: "2021-08-01", Value: 0.065},
	{From: "2021-10-01", Value: 0.0675},
	{From: "2021-11-01", Value: 0.075},
	{From: "2022-01-01", Value: 0.085},
	{From: "2022-03-01", Value: 0.20},
	{From: "2022-05-01", Value: 0.14},
	{From: "2022-06-01", Value: 0.11},
	{From: "2022-07-01", Value: 0.095},
	{From: "2022-08-01", Value: 0.08},
	{From: "2022-10-01", Value: 0.075},
	{From: "2023-08-01", Value: 0.085},
	{From: "2023-09-01", Value: 0.12},
	{From: "2023-10-01", Value: 0.13},
	{From: "2023-11-01", Value: 0.15},
	{From: "2024-01-01", Value: 0.16},
	{From: "2024-08-01", Value: 0.18},
	{From: "2024-10-01", Value: 0.19},
	{From: "2024-11-01", Value: 0.21},
	{From: "2025-07-01", Value: 0.20},
	{From: "2025-08-01", Value: 0.18},
	{From: "2025-10-01", Value: 0.17},
	{From: "2025-11-01", Value: 0.165},
	{From: "2026-01-01", Value: 0.16},
	{From: "2026-03-01", Value: 0.155},
	{From: "2026-04-01", Value: 0.15},
	{From: "2026-05-01", Value: 0.145},
	{From: "2026-07-01", Value: 0.1425},
	{From: "2026-08-01", Value: 0.14},
}

func main() {
	if err := run(); err != nil {
		fmt.Fprintln(os.Stderr, "ошибка:", err)
		os.Exit(1)
	}
}

func run() error {
	calcPath, err := findWorker()
	if err != nil {
		return err
	}

	excelPath := ""
	if len(os.Args) > 1 {
		excelPath = os.Args[1]
	} else {
		excelPath, err = findDealsFile()
		if err != nil {
			return err
		}
	}

	rows, err := readExcel(excelPath, 0)
	if err != nil {
		return fmt.Errorf("чтение %s: %w", excelPath, err)
	}

	supplement, err := readSupplement()
	if err != nil {
		log.Printf("предупреждение: не удалось прочитать supplement: %v", err)
	}

	if err := writeRates("rates.json"); err != nil {
		return fmt.Errorf("запись rates.json: %w", err)
	}

	var lines []string
	for _, row := range rows {
		if isEmpty(row["deal_id"]) {
			continue
		}
		get := func(k string) string { return row[k] }
		line, buildErr := buildLine(get, supplement)
		if buildErr != nil {
			lines = append(lines, "")
			continue
		}
		lines = append(lines, line)
	}

	const resultDir = "result"
	if err := os.RemoveAll(resultDir); err != nil {
		return fmt.Errorf("очистка %s: %w", resultDir, err)
	}

	cmd := exec.Command(calcPath, resultDir)
	cmd.Stdin = strings.NewReader(strings.Join(lines, "\n") + "\n")
	cmd.Stdout = os.Stdout
	cmd.Stderr = os.Stderr
	if err := cmd.Run(); err != nil {
		return fmt.Errorf("воркер завершился с ошибкой: %w", err)
	}
	return nil
}

func findWorker() (string, error) {
	name := "worker"
	if runtime.GOOS == "windows" {
		name = "worker.exe"
	}
	abs, err := filepath.Abs(name)
	if err != nil {
		return "", err
	}
	if _, err := os.Stat(abs); err != nil {
		return "", fmt.Errorf("воркер не найден по пути %s: %w", abs, err)
	}
	return abs, nil
}

func findDealsFile() (string, error) {
	matches, err := filepath.Glob("*.xlsx")
	if err != nil {
		return "", err
	}
	sort.Strings(matches)
	for _, m := range matches {
		base := filepath.Base(m)
		if strings.HasPrefix(base, "Расчеты") || strings.HasPrefix(base, "~$") {
			continue
		}
		return m, nil
	}
	return "", fmt.Errorf("не найден файл со сделками (*.xlsx, не начинающийся с 'Расчеты' или '~$')")
}

func readExcel(path string, sheetIdx int) ([]map[string]string, error) {
	f, err := excelize.OpenFile(path)
	if err != nil {
		return nil, err
	}
	defer f.Close()

	sheets := f.GetSheetList()
	if sheetIdx >= len(sheets) {
		return nil, fmt.Errorf("лист #%d не найден (доступно: %d)", sheetIdx, len(sheets))
	}
	rows, err := f.GetRows(sheets[sheetIdx], excelize.Options{RawCellValue: true})
	if err != nil {
		return nil, err
	}
	if len(rows) == 0 {
		return nil, nil
	}

	headers := rows[0]
	out := make([]map[string]string, 0, len(rows)-1)
	for _, r := range rows[1:] {
		m := make(map[string]string, len(headers))
		for i, h := range headers {
			if i < len(r) {
				m[h] = r[i]
			}
		}
		out = append(out, m)
	}
	return out, nil
}

func readSupplement() (map[int][]principalPair, error) {
	matches, err := filepath.Glob("Расчеты*.xlsx")
	if err != nil || len(matches) == 0 {
		return nil, nil
	}
	sort.Strings(matches)

	f, err := excelize.OpenFile(matches[0])
	if err != nil {
		return nil, err
	}
	defer f.Close()

	const sheetName = "Тестовые сделки"
	hasSheet := false
	for _, s := range f.GetSheetList() {
		if s == sheetName {
			hasSheet = true
			break
		}
	}
	if !hasSheet {
		return nil, nil
	}

	rows, err := f.GetRows(sheetName, excelize.Options{RawCellValue: true})
	if err != nil {
		return nil, err
	}
	if len(rows) < 2 {
		return nil, nil
	}

	headers := rows[0]
	dealIDIdx, ppIdx := -1, -1
	for i, h := range headers {
		switch h {
		case "deal_id":
			dealIDIdx = i
		case "principal_payment":
			ppIdx = i
		}
	}
	if dealIDIdx < 0 || ppIdx < 0 {
		return nil, nil
	}

	out := map[int][]principalPair{}
	for _, r := range rows[1:] {
		if dealIDIdx >= len(r) || ppIdx >= len(r) {
			continue
		}
		dealIDStr := strings.TrimSpace(r[dealIDIdx])
		ppStr := strings.TrimSpace(r[ppIdx])
		if dealIDStr == "" || ppStr == "" {
			continue
		}
		dealID, err := strconv.Atoi(dealIDStr)
		if err != nil {
			continue
		}
		var pairs []principalPair
		for _, tok := range strings.Fields(ppStr) {
			parts := strings.SplitN(tok, ",", 2)
			if len(parts) != 2 {
				continue
			}
			secStr := secs(parts[0])
			if secStr == "" {
				continue
			}
			sec, err := strconv.Atoi(secStr)
			if err != nil {
				continue
			}
			amount, err := strconv.ParseFloat(parts[1], 64)
			if err != nil {
				continue
			}
			pairs = append(pairs, principalPair{Seconds: sec, Amount: amount})
		}
		if len(pairs) > 0 {
			sort.Slice(pairs, func(i, j int) bool {
				if pairs[i].Seconds != pairs[j].Seconds {
					return pairs[i].Seconds < pairs[j].Seconds
				}
				return pairs[i].Amount < pairs[j].Amount
			})
			out[dealID] = pairs
		}
	}
	return out, nil
}

// writeRates пишет rates.json в формате {"CBKEY1M": [...]}.
func writeRates(path string) error {
	payload := map[string][]SeriesRate{"CBKEY1M": keyRates}
	f, err := os.Create(path)
	if err != nil {
		return err
	}
	defer f.Close()

	enc := json.NewEncoder(f)
	enc.SetIndent("", " ")
	enc.SetEscapeHTML(false)
	return enc.Encode(payload)
}
