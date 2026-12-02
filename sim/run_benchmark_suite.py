#!/usr/bin/env python3

import argparse
import csv
import json
import statistics
import sys
import time
import urllib.error
import urllib.request
from collections import Counter, defaultdict
from concurrent.futures import ThreadPoolExecutor, as_completed
from datetime import datetime, timezone
from pathlib import Path


ROOT = Path(__file__).resolve().parents[1]
CSV_COLUMNS = [
    "query_id",
    "query_type",
    "raw_request_json",
    "lanes",
    "coalesced_batch_size",
    "coalesced_unique_queries",
    "scan_reused",
    "queue_wait_ms",
    "system_state_before",
    "translator_selected_approach",
    "selection_reason",
    "slice_range_or_batch_plan",
    "records_scanned",
    "compute_cycles",
    "dma_cycles",
    "total_cycles",
    "wall_time_ms",
    "system_state_after",
    "hit_count",
    "sample_matched_skus_mpns",
    "golden_parity_status",
    "output_summary",
]


class ApiError(RuntimeError):
    def __init__(self, status, message):
        super().__init__(message)
        self.status = status


def request_json(base_url, path, body=None, timeout=600):
    data = None if body is None else json.dumps(body).encode("utf-8")
    headers = {"Content-Type": "application/json"} if data is not None else {}
    request = urllib.request.Request(
        base_url + path,
        data=data,
        headers=headers,
        method="GET" if data is None else "POST",
    )
    try:
        with urllib.request.urlopen(request, timeout=timeout) as response:
            return json.loads(response.read())
    except urllib.error.HTTPError as error:
        detail = error.read().decode("utf-8", errors="replace")
        raise ApiError(error.code, detail) from error


def wait_for_server(base_url):
    last_error = None
    for _ in range(120):
        try:
            return request_json(base_url, "/health", timeout=2)
        except (ApiError, OSError, TimeoutError) as error:
            last_error = error
            time.sleep(0.25)
    raise RuntimeError(f"benchmark API did not become ready: {last_error}")


def category_plan(request_body, categories, total_records, approach):
    if approach == "C":
        category_id = request_body.get("category_id")
        category = categories.get(str(category_id))
        if category is not None:
            return f"[{category['start']},{category['end']})"
    if approach == "B":
        return (
            f"micro-batch size {request_body.get('batch_size', 256)} "
            f"over {total_records} records"
        )
    if approach == "A":
        return (
            f"full sweep over {total_records} records "
            f"(batch_size={request_body.get('batch_size', 256)})"
        )
    return ""


def sample_hits(matches, maximum=5):
    return [
        {
            "index": match["index"],
            "sku": f"{int(match['sku']):08X}",
            "mpn": match["mpn"],
        }
        for match in matches[:maximum]
    ]


def write_summary(path, rows, dataset_count, query_count):
    successful = [row for row in rows if row["golden_parity_status"] == "PASS"]
    by_lane = defaultdict(list)
    by_type = Counter()
    by_approach = Counter()
    scan_reuses = 0
    for row in rows:
        by_lane[int(row["lanes"])].append(row)
        by_type[row["query_type"]] += 1
        by_approach[row["translator_selected_approach"]] += 1
        scan_reuses += str(row["scan_reused"]).lower() == "true"

    lines = [
        "# Client Query Benchmark Summary",
        "",
        f"- Generated at (UTC): {datetime.now(timezone.utc).isoformat()}",
        f"- Catalog records: {dataset_count:,}",
        f"- Distinct query templates: {query_count}",
        f"- Query executions: {len(rows)} ({len(rows) // 2} per lane configuration)",
        f"- Golden-model parity: {len(successful)}/{len(rows)} "
        f"({(100.0 * len(successful) / len(rows)) if rows else 0:.1f}%)",
        f"- Reused identical-predicate scans: {scan_reuses}",
        "",
        "## Execution totals",
        "",
        "| Lanes | Executions | Hits | Compute cycles | DMA cycles | Total wall cycles | Mean wall time (ms) |",
        "| ---: | ---: | ---: | ---: | ---: | ---: | ---: |",
    ]
    for lanes, lane_rows in sorted(by_lane.items()):
        lines.append(
            f"| {lanes} | {len(lane_rows)} | "
            f"{sum(int(row['hit_count'] or 0) for row in lane_rows)} | "
            f"{sum(int(row['compute_cycles'] or 0) for row in lane_rows)} | "
            f"{sum(int(row['dma_cycles'] or 0) for row in lane_rows)} | "
            f"{sum(int(row['total_cycles'] or 0) for row in lane_rows)} | "
            f"{statistics.mean(float(row['wall_time_ms'] or 0) for row in lane_rows):.2f} |"
        )
    lines.extend(
        [
            "",
            "## Coalescing",
            "",
            "| Lanes | Mean coalesced batch size | Mean queue wait (ms) |",
            "| ---: | ---: | ---: |",
        ]
    )
    for lanes, lane_rows in sorted(by_lane.items()):
        lines.append(
            f"| {lanes} | "
            f"{statistics.mean(int(row['coalesced_batch_size'] or 1) for row in lane_rows):.2f} | "
            f"{statistics.mean(float(row['queue_wait_ms'] or 0) for row in lane_rows):.3f} |"
        )

    lines.extend(["", "## Query coverage", ""])
    lines.extend(
        f"- `{query_type}`: {count} executions"
        for query_type, count in sorted(by_type.items())
    )
    lines.append("")
    lines.append(
        "- Selected approaches: "
        + ", ".join(
            f"{approach}={by_approach[approach]}"
            for approach in ("A", "B", "C")
            if by_approach[approach]
        )
    )
    lines.extend(
        [
            "",
            "A query execution passes only when the API worker reports successful "
            "C++ golden-model hit-set parity with zero mismatches. `DMA cycles` "
            "uses the simulator's reported DMA transfer cycles; `Total wall "
            "cycles` uses the reported end-to-end wall-cycle counter.",
            "The coalescer shares one catalog load per batch and reuses scans "
            "for identical query predicates; distinct predicates retain separate "
            "hardware scans. Per-request cycle telemetry can therefore refer to "
            "work shared with another request.",
            "",
        ]
    )
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text("\n".join(lines), encoding="utf-8")


def run(args):
    base_url = args.base_url.rstrip("/")
    health = wait_for_server(base_url)
    if health.get("dataset_loaded"):
        raise RuntimeError(
            "benchmark server must start with an unloaded catalog"
        )

    loaded = request_json(
        base_url,
        "/v1/load",
        {"source": "json", "path": args.catalog},
    )
    dataset_count = int(loaded["record_count"])
    if dataset_count != args.expected_records:
        raise RuntimeError(
            f"loaded {dataset_count} records; expected {args.expected_records}"
        )
    categories = {
        str(category["category_id"]): category
        for category in loaded["categories"]
    }

    suite_path = ROOT / args.query_suite
    suite = json.loads(suite_path.read_text(encoding="utf-8"))
    queries = suite["queries"]
    if not queries:
        raise RuntimeError("query suite must contain at least one query")

    tasks = []
    for entry in queries:
        for lanes in args.lanes:
            request_body = dict(entry["request"])
            request_body["lanes"] = lanes
            if args.concurrency > 1:
                request_body.setdefault("include_matches", False)
            raw_request = json.dumps(
                request_body, separators=(",", ":"), sort_keys=True
            )
            tasks.append((entry, lanes, request_body, raw_request))

    def execute(task):
        entry, lanes, request_body, raw_request = task
        started = time.perf_counter()
        try:
            result = request_json(base_url, "/v1/search", request_body)
            elapsed_ms = (time.perf_counter() - started) * 1000
            telemetry = result["telemetry"]
            matches = result.get("matches", [])
            approach = result["selected_approach"]
            scan_records = int(
                telemetry.get("records_scanned", telemetry["scan_records"])
            )
            hit_count = int(telemetry["hit_count"])
            parity = (
                result.get("golden_model_match") is True
                and int(result.get("hit_set_mismatches", -1)) == 0
            )
            if approach == "C" and scan_records == 0:
                state_after = "COMPLETED_EMPTY_SLICE"
            elif hit_count == 0:
                state_after = "COMPLETED_ZERO_HITS"
            else:
                state_after = "COMPLETED_OK"
            row = {
                "query_id": entry["query_id"],
                "query_type": entry["query_type"],
                "raw_request_json": raw_request,
                "lanes": lanes,
                "coalesced_batch_size": telemetry["coalesced_batch_size"],
                "coalesced_unique_queries": telemetry[
                    "coalesced_unique_queries"
                ],
                "scan_reused": telemetry["scan_reused"],
                "queue_wait_ms": f"{telemetry['queue_wait_ms']:.3f}",
                "system_state_before": "CATALOG_LOADED",
                "translator_selected_approach": approach,
                "selection_reason": result["selection_reason"],
                "slice_range_or_batch_plan": category_plan(
                    request_body, categories, dataset_count, approach
                ),
                "records_scanned": scan_records,
                "compute_cycles": telemetry["compute_cycles"],
                "dma_cycles": telemetry["dma_transfer_cycles"],
                "total_cycles": telemetry["wall_cycles"],
                "wall_time_ms": f"{elapsed_ms:.3f}",
                "system_state_after": state_after,
                "hit_count": hit_count,
                "sample_matched_skus_mpns": json.dumps(
                    sample_hits(matches), separators=(",", ":")
                ),
                "golden_parity_status": "PASS" if parity else "FAIL",
                "output_summary": (
                    f"{hit_count} hits; sample indices="
                    + json.dumps(
                        result.get("matching_indices", [])[:5],
                        separators=(",", ":"),
                    )
                ),
            }
            return row, parity, (
                f"[{'PASS' if parity else 'FAIL'}] "
                f"{entry['query_id']} lanes={lanes} "
                f"approach={approach} hits={hit_count} "
                f"batch={telemetry['coalesced_batch_size']} "
                f"queue_ms={telemetry['queue_wait_ms']:.2f} "
                f"wall_ms={elapsed_ms:.2f}"
            )
        except (
            ApiError,
            KeyError,
            TypeError,
            ValueError,
            OSError,
            TimeoutError,
        ) as error:
            elapsed_ms = (time.perf_counter() - started) * 1000
            message = (
                f"API execution failed (HTTP {error.status}): {error}"
                if isinstance(error, ApiError)
                else f"API execution failed: {error}"
            )
            row = {
                "query_id": entry["query_id"],
                "query_type": entry["query_type"],
                "raw_request_json": raw_request,
                "lanes": lanes,
                "coalesced_batch_size": "",
                "coalesced_unique_queries": "",
                "scan_reused": "",
                "queue_wait_ms": "",
                "system_state_before": "CATALOG_LOADED",
                "translator_selected_approach": "",
                "selection_reason": "",
                "slice_range_or_batch_plan": "",
                "records_scanned": "",
                "compute_cycles": "",
                "dma_cycles": "",
                "total_cycles": "",
                "wall_time_ms": f"{elapsed_ms:.3f}",
                "system_state_after": "FAILED",
                "hit_count": "",
                "sample_matched_skus_mpns": "[]",
                "golden_parity_status": "FAIL",
                "output_summary": message,
            }
            return row, False, f"[FAIL] {entry['query_id']} lanes={lanes}: {message}"

    rows = []
    failures = 0
    total = len(tasks)
    with ThreadPoolExecutor(max_workers=args.concurrency) as executor:
        futures = [executor.submit(execute, task) for task in tasks]
        for future in as_completed(futures):
            row, passed, message = future.result()
            rows.append(row)
            failures += not passed
            print(message, file=sys.stderr if not passed else sys.stdout)
            print(f"Progress: {len(rows)}/{total}", flush=True)

    report_csv = ROOT / args.report_csv
    report_summary = ROOT / args.report_summary
    report_csv.parent.mkdir(parents=True, exist_ok=True)
    with report_csv.open("w", newline="", encoding="utf-8") as destination:
        writer = csv.DictWriter(destination, fieldnames=CSV_COLUMNS)
        writer.writeheader()
        writer.writerows(rows)
    write_summary(report_summary, rows, dataset_count, len(queries))
    print(f"CSV report: {report_csv}")
    print(f"Summary: {report_summary}")
    if failures:
        raise RuntimeError(
            f"{failures}/{total} query executions failed golden parity or API execution"
        )
    print(f"PASS: {total}/{total} query executions matched the golden model")


def main():
    parser = argparse.ArgumentParser(
        description="Run client queries against the local demo API and export reports."
    )
    parser.add_argument("--base-url", default="http://127.0.0.1:18081")
    parser.add_argument("--catalog", default="data/catalog_50k.json")
    parser.add_argument("--expected-records", type=int, default=50000)
    parser.add_argument("--concurrency", type=int, default=1)
    parser.add_argument(
        "--query-suite", default="data/client_queries.json"
    )
    parser.add_argument(
        "--report-csv", default="reports/query_execution_report.csv"
    )
    parser.add_argument(
        "--report-summary", default="reports/query_execution_summary.md"
    )
    parser.add_argument("--lanes", type=int, nargs="+", default=[8, 16])
    args = parser.parse_args()
    if any(lanes not in (8, 16) for lanes in args.lanes):
        parser.error("--lanes values must be 8 or 16")
    if args.concurrency < 1 or args.concurrency > 256:
        parser.error("--concurrency must be between 1 and 256")
    try:
        run(args)
    except Exception as error:
        print(f"benchmark suite failed: {error}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
