package main

import (
	"fmt"
	"sort"
	"strconv"
	"strings"
	"time"
)

var epoch = time.Date(1970, 1, 1, 0, 0, 0, 0, time.UTC)

var discMap = map[string]int{
	"ANN":    1,
	"RGM":    2,
	"SIMPLE": 3,
}

var rateTypeMap = map[string]int{
	"FIXED": 1,
	"FLOAT": 2,
}

var dayConvMap = map[string]int{
	"ACT/ACT":      1,
	"ACT/ACT ISDA": 2,
	"ACT/365":      3,
}

var dateFormats = []string{
	"02.01.2006",
	"02.01.06",
	"2006-01-02",
	"2006-01-02 15:04:05",
	"2006-01-02T15:04:05",
	"1/2/2006",
	"1/2/06",
	"02/01/2006",
	"02/01/06",
	"2006/01/02",
}

type principalPair struct {
	Seconds int
	Amount  float64
}

func isEmpty(s string) bool {
	return strings.TrimSpace(s) == ""
}

func reprFloat(f float64) string {
	out := strconv.FormatFloat(f, 'g', -1, 64)
	if !strings.ContainsAny(out, ".eE") {
		out += ".0"
	}
	return out
}

func toDate(s string) (time.Time, bool) {
	s = strings.TrimSpace(s)
	if s == "" {
		return time.Time{}, false
	}

	if f, err := strconv.ParseFloat(s, 64); err == nil && f >= 20000 && f < 100000 {
		days := int(f) - 25569
		return epoch.AddDate(0, 0, days), true
	}

	for _, layout := range dateFormats {
		if t, err := time.Parse(layout, s); err == nil {
			return t, true
		}
	}

	if len(s) > 19 {
		short := s[:19]
		for _, layout := range dateFormats {
			if t, err := time.Parse(layout, short); err == nil {
				return t, true
			}
		}
	}

	return time.Time{}, false
}

func secs(s string) string {
	t, ok := toDate(s)
	if !ok {
		return ""
	}
	days := int(t.Sub(epoch).Hours() / 24)
	return strconv.Itoa(days * 86400)
}

func periodCode(s string) (string, bool) {
	if isEmpty(s) {
		return "", true
	}
	s = strings.ToUpper(strings.TrimSpace(s))
	if s == "ENDDATE" {
		return "0", true
	}
	sign := 1
	if strings.HasPrefix(s, "-") {
		sign = -1
	}
	s = strings.TrimLeft(s, "+-")
	if len(s) < 2 {
		return "", false
	}
	n, err := strconv.Atoi(s[:len(s)-1])
	if err != nil {
		return "", false
	}
	var code int
	switch s[len(s)-1] {
	case 'M':
		code = n
	case 'Y':
		code = 12 * n
	case 'Q':
		code = 3 * n
	case 'D':
		code = 1000000 + n
	case 'W':
		code = 1000000 + 7*n
	default:
		return "", false
	}
	return strconv.Itoa(sign * code), true
}

func txt(s string) string {
	if isEmpty(s) {
		return ""
	}
	return strings.TrimSpace(s)
}

func mustInt(s, name string) int {
	v, err := strconv.Atoi(strings.TrimSpace(s))
	if err != nil {
		panic(fmt.Sprintf("%s: invalid int %q", name, s))
	}
	return v
}

func mustSecs(s, name string) string {
	if isEmpty(s) {
		return ""
	}
	t, ok := toDate(s)
	if !ok {
		panic(fmt.Sprintf("%s: invalid date %q", name, s))
	}
	days := int(t.Sub(epoch).Hours() / 24)
	return strconv.Itoa(days * 86400)
}

func mustDatesList(s, name string) []string {
	if isEmpty(s) {
		return nil
	}
	seen := map[string]bool{}
	var out []string
	for _, p := range strings.Fields(s) {
		t, ok := toDate(p)
		if !ok {
			panic(fmt.Sprintf("%s: invalid date %q", name, p))
		}
		days := int(t.Sub(epoch).Hours() / 24)
		sec := strconv.Itoa(days * 86400)
		if !seen[sec] {
			seen[sec] = true
			out = append(out, sec)
		}
	}
	sort.Slice(out, func(i, j int) bool {
		a, _ := strconv.Atoi(out[i])
		b, _ := strconv.Atoi(out[j])
		return a < b
	})
	return out
}

func mustNum(s, name string) string {
	if isEmpty(s) {
		return ""
	}
	f, err := strconv.ParseFloat(strings.TrimSpace(s), 64)
	if err != nil {
		panic(fmt.Sprintf("%s: invalid number %q", name, s))
	}
	return strconv.Itoa(int(f))
}

func mustFlt(s, name string) string {
	if isEmpty(s) {
		return ""
	}
	f, err := strconv.ParseFloat(strings.TrimSpace(s), 64)
	if err != nil {
		panic(fmt.Sprintf("%s: invalid float %q", name, s))
	}
	return reprFloat(f)
}

func mustPeriod(s, name string) string {
	if isEmpty(s) {
		return ""
	}
	out, ok := periodCode(s)
	if !ok {
		panic(fmt.Sprintf("%s: invalid period %q", name, s))
	}
	return out
}

func mustCode(m map[string]int, s, name string) string {
	s = strings.TrimSpace(s)
	if s == "" {
		return ""
	}
	v, ok := m[s]
	if !ok {
		panic(fmt.Sprintf("%s: unknown code %q", name, s))
	}
	return strconv.Itoa(v)
}

func mustCodeRequired(m map[string]int, s, name string) string {
	s = strings.TrimSpace(s)
	if s == "" {
		panic(fmt.Sprintf("%s: required but empty", name))
	}
	v, ok := m[s]
	if !ok {
		panic(fmt.Sprintf("%s: unknown code %q", name, s))
	}
	return strconv.Itoa(v)
}

func buildLine(get func(string) string, supplement map[int][]principalPair) (out string, err error) {
	defer func() {
		if r := recover(); r != nil {
			err = fmt.Errorf("%v", r)
		}
	}()

	dealID := mustInt(get("deal_id"), "deal_id")

	prinDates := mustDatesList(get("principal_payment"), "principal_payment")
	var prinAmounts []string
	if len(prinDates) > 0 {
		if sup, ok := supplement[dealID]; ok {
			prinDates = nil
			prinAmounts = nil
			for _, p := range sup {
				prinDates = append(prinDates, strconv.Itoa(p.Seconds))
				prinAmounts = append(prinAmounts, reprFloat(p.Amount))
			}
		}
	}

	fields := []string{
		strconv.Itoa(dealID),
		mustSecs(get("report_dttm"), "report_dttm"),
		mustSecs(get("maturity_dttm"), "maturity_dttm"),
		mustSecs(get("deal_dttm"), "deal_dttm"),
		mustCodeRequired(discMap, get("discriminator"), "discriminator"),
		mustCode(rateTypeMap, get("rate_type_cd"), "rate_type_cd"),
		mustFlt(get("interest_rate"), "interest_rate"),
		mustFlt(get("base_indicator_rate"), "base_indicator_rate"),
		txt(get("base_indicator")),
		mustSecs(get("interest_payment_rule_start_dttm"), "interest_payment_rule_start_dttm"),
		mustPeriod(get("interest_payment_rule_period_cd"), "interest_payment_rule_period_cd"),
		mustNum(get("interest_payment_rule_day_num"), "interest_payment_rule_day_num"),
		mustCode(dayConvMap, get("day_convention_cd"), "day_convention_cd"),
		mustSecs(get("regular_payment_rule_start_dttm"), "regular_payment_rule_start_dttm"),
		mustPeriod(get("regular_payment_rule_period_cd"), "regular_payment_rule_period_cd"),
		mustNum(get("regular_payment_rule_day_num"), "regular_payment_rule_day_num"),
		mustSecs(get("repricing_rule_start_dttm"), "repricing_rule_start_dttm"),
		mustPeriod(get("repricing_rule_period_cd"), "repricing_rule_period_cd"),
		mustNum(get("repricing_rule_day_num"), "repricing_rule_day_num"),
		mustFlt(get("accrued_interest"), "accrued_interest"),
		mustFlt(get("current_principal_amt"), "current_principal_amt"),
		strings.Join(mustDatesList(get("interest_payment"), "interest_payment"), ","),
		strings.Join(prinDates, ","),
		strings.Join(prinAmounts, ","),
		strings.Join(mustDatesList(get("repricing_dttm_schedule"), "repricing_dttm_schedule"), ","),
		"", "", "", "",
		mustFlt(get("cap_limit_interest_rate"), "cap_limit_interest_rate"),
		mustFlt(get("floor_limit_interest_rate"), "floor_limit_interest_rate"),
		mustPeriod(get("indicator_lag_cd"), "indicator_lag_cd"),
		mustCode(rateTypeMap, get("sub_rate_type_cd"), "sub_rate_type_cd"),
		mustFlt(get("sub_interest_rate"), "sub_interest_rate"),
		txt(get("sub_float_indicator")),
		mustFlt(get("sub_coeff_index"), "sub_coeff_index"),
		mustSecs(get("sub_payment_rule_start_dttm"), "sub_payment_rule_start_dttm"),
		mustPeriod(get("sub_payment_rule_period_cd"), "sub_payment_rule_period_cd"),
		mustNum(get("sub_payment_rule_day_num"), "sub_payment_rule_day_num"),
		mustSecs(get("sub_repricing_rule_start_dttm"), "sub_repricing_rule_start_dttm"),
		mustPeriod(get("sub_repricing_rule_period_cd"), "sub_repricing_rule_period_cd"),
		mustNum(get("sub_repricing_rule_day_num"), "sub_repricing_rule_day_num"),
		mustFlt(get("sub_cap_limit_interest_rate"), "sub_cap_limit_interest_rate"),
		mustFlt(get("sub_floor_limit_interest_rate"), "sub_floor_limit_interest_rate"),
		mustPeriod(get("sub_indicator_lag_cd"), "sub_indicator_lag_cd"),
		txt(get("behavior_model_cd")),
	}
	return strings.Join(fields, ";"), nil
}
