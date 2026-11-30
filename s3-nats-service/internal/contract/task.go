package contract

type Task struct {
	TaskID          string `json:"task_id"`
	RunID           string `json:"run_id"`
	BatchID         string `json:"batch_id"`
	SnapshotID      string `json:"snapshot_id"`
	Stage           string `json:"stage"`
	Attempt         int    `json:"attempt"`
	PortfolioID     string `json:"portfolio_id"`
	ReportDttm      string `json:"report_dttm"`
	SourceURI       string `json:"source_uri"`
	SourceVersionID string `json:"source_version_id"`
	SourceETag      string `json:"source_etag"`
	CurvesURI       string `json:"curves_uri"`
	DealIDsLink     string `json:"deal_ids_link"`
	OutputPrefix    string `json:"output_prefix"`
}

type Result struct {
	TaskID          string `json:"task_id"`
	RunID           string `json:"run_id"`
	BatchID         string `json:"batch_id"`
	SnapshotID      string `json:"snapshot_id"`
	Stage           string `json:"stage"`
	PortfolioID     string `json:"portfolio_id"`
	Status          string `json:"status"`
	OutputURI       string `json:"output_uri"`
	DealsIn         int    `json:"deals_in"`
	DealsCalculated int    `json:"deals_calculated"`
	DealsFailed     int    `json:"deals_failed"`
	Error           string `json:"error,omitempty"`
}
