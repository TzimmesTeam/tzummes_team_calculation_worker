import argparse
import os
import sys
from collections import Counter

import psycopg
from psycopg.rows import dict_row

DEFAULT_CONNINFO = "host=localhost port=5432 dbname=deal_db user=deal_user password=deal_pass"


def print_summary(conn):
    with conn.cursor(row_factory=dict_row) as cur:
        cur.execute("""
            SELECT run_id, batch_id,
                   count(*) FILTER (WHERE status='ok')    AS ok,
                   count(*) FILTER (WHERE status='error') AS error,
                   count(*)                               AS total
            FROM deal
            GROUP BY run_id, batch_id
            ORDER BY run_id DESC, batch_id
        """)
        rows = cur.fetchall()

    if not rows:
        print("(пусто — ни одной сделки в БД)")
        return

    print(f"{'run_id':>18}  {'batch_id':>10}  {'ok':>6}  {'error':>6}  {'total':>6}")
    print("-" * 60)
    for r in rows:
        print(f"{r['run_id']:>18}  {r['batch_id']:>10}  "
              f"{r['ok']:>6}  {r['error']:>6}  {r['total']:>6}")


def print_deals(conn, run_id, batch_id=None, show_flows=False):
    sql = """
        SELECT id, run_id, batch_id, status, flow_ids
        FROM deal
        WHERE run_id = %s
    """
    params = [run_id]
    if batch_id is not None:
        sql += " AND batch_id = %s"
        params.append(batch_id)
    sql += " ORDER BY id"

    with conn.cursor(row_factory=dict_row) as cur:
        cur.execute(sql, params)
        deals = cur.fetchall()

    if not deals:
        print(f"(нет сделок для run_id={run_id}"
              f"{f', batch_id={batch_id}' if batch_id is not None else ''})")
        return

    print(f"{'deal_id':>10}  {'batch':>10}  {'status':<6}  {'flows':>5}")
    print("-" * 45)
    for d in deals:
        print(f"{d['id']:>10}  {d['batch_id']:>10}  "
              f"{d['status']:<6}  {len(d['flow_ids']):>5}")

    if show_flows:
        for d in deals:
            if not d["flow_ids"]:
                continue
            print(f"\n--- flows of deal {d['id']} (status={d['status']}) ---")
            with conn.cursor(row_factory=dict_row) as cur:
                cur.execute("""
                    SELECT id, date, type, amount, balance_after, days
                    FROM flow
                    WHERE id = ANY(%s)
                    ORDER BY date, id
                """, (d["flow_ids"],))
                for f in cur.fetchall():
                    print(f"  {f['id']:>6}  {f['date']}  "
                          f"{f['type']:<12}  amount={f['amount']:>16.6f}  "
                          f"bal_after={f['balance_after']:>16.6f}  days={f['days']:>4}")


def print_flows(conn, deal_id):
    with conn.cursor(row_factory=dict_row) as cur:
        cur.execute("SELECT status, flow_ids FROM deal WHERE id = %s", (deal_id,))
        deal = cur.fetchone()

    if not deal:
        print(f"(deal {deal_id} не найден)")
        return

    print(f"deal {deal_id} — status={deal['status']}, flows={len(deal['flow_ids'])}")
    if not deal["flow_ids"]:
        return

    with conn.cursor(row_factory=dict_row) as cur:
        cur.execute("""
            SELECT id, date, type, amount, balance_after, days
            FROM flow
            WHERE id = ANY(%s)
            ORDER BY date, id
        """, (deal["flow_ids"],))
        rows = cur.fetchall()

    print(f"{'id':>6}  {'date':<10}  {'type':<14}  "
          f"{'amount':>18}  {'balance_after':>18}  {'days':>4}")
    print("-" * 90)
    for f in rows:
        print(f"{f['id']:>6}  {f['date']:<10}  {f['type']:<14}  "
              f"{f['amount']:>18.6f}  {f['balance_after']:>18.6f}  {f['days']:>4}")

    # доп. статистика
    by_type = Counter(f["type"] for f in rows)
    print("\nпо типам:", ", ".join(f"{k}={v}" for k, v in by_type.items()))


def main():
    p = argparse.ArgumentParser(description="Посмотреть результаты worker'а в Postgres")
    p.add_argument("--run", type=int, help="run_id (если не задан — сводка по всем)")
    p.add_argument("--batch", type=int, help="batch_id (опционально)")
    p.add_argument("--deal", type=int, help="показать потоки конкретной сделки")
    p.add_argument("--flows", action="store_true", help="показать потоки для всех найденных сделок")
    args = p.parse_args()

    conninfo = os.environ.get("PG_CONNINFO", DEFAULT_CONNINFO)
    with psycopg.connect(conninfo) as conn:
        if args.deal is not None:
            print_flows(conn, args.deal)
        elif args.run is None:
            print_summary(conn)
        else:
            print_deals(conn, args.run, args.batch, show_flows=args.flows)


if __name__ == "__main__":
    try:
        main()
    except psycopg.OperationalError as e:
        print(f"не удалось подключиться к Postgres: {e}", file=sys.stderr)
        sys.exit(1)