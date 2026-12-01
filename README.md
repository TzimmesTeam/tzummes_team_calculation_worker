# tzummes_team_calculation_worker
calculation worker

сам воркер написан на c++ , а вот связка с другими сервисами на go
воркер не пименяет кривые

пример входных данных
{
  "task_id": "1a5332ab-d9bd-4d8c-9bb9-b806b06eab54",
  "run_id": "080d7600-8a5e-4356-8b91-9f97b292716b",
  "batch_id": "b4c5d6e7-f8a9-4b0c-9d1e-2f3a4b5c6d7e",
  "snapshot_id": "ab12",
  "stage": "cashflow",
  "attempt": 1,
  "portfolio_id": "portfolio-1",
  "report_dttm": "2026-11-16",
  "source_uri": "s3://curated/source=core_banking/ingest_date=2026-11-16/snapshot_id=ab12/deals.parquet",
  "deal_ids_link": "s3://artifacts/runs/080d7600/plans/t1/batches/seq=1/ids.parquet",
  "output_prefix": "s3://curated/cf_projection/run_id=080d7600/task_id=1a5332ab/"
}

успех
{
  "task_id": "1a5332ab-d9bd-4d8c-9bb9-b806b06eab54",
  "status": "success",
  "output_links": [
    { "uri": "s3://curated/cf_projection/run_id=080d7600/task_id=1a5332ab/result.parquet" }
  ]
}

ошибка 
{
  "task_id": "1a5332ab-d9bd-4d8c-9bb9-b806b06eab54",
  "status": "error",
  "error": "download source: no such key"
}

формат результата

run_id string

batch_id string

task_id string

deal_id int64 Идентификатор сделки.

date string (YYYY-MM-DD) Дата потока.

type string interest, principal, close.

amount float64 Сумма потока.

balance_after float64 Остаток основного долга после потока.

days int64 Количество дней в периоде.