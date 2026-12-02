#!/usr/bin/env python3

import json
import os
import sys
import tempfile
import time
import urllib.error
import urllib.request
from concurrent.futures import ThreadPoolExecutor


def request(base_url, path, body=None):
    data = None if body is None else json.dumps(body).encode()
    headers = {"Content-Type": "application/json"} if data is not None else {}
    req = urllib.request.Request(
        base_url + path, data=data, headers=headers, method="GET" if data is None else "POST"
    )
    try:
        with urllib.request.urlopen(req, timeout=30) as response:
            return json.loads(response.read())
    except urllib.error.HTTPError as error:
        raise RuntimeError(
            f"{path} returned HTTP {error.code}: {error.read().decode()}"
        ) from error


def wait_for_health(base_url):
    for _ in range(60):
        try:
            return request(base_url, "/health")
        except (urllib.error.URLError, TimeoutError):
            time.sleep(0.25)
    raise RuntimeError("demo API did not become ready")


def check_search(base_url, body, approach, expected_count=None):
    result = request(base_url, "/v1/search", body)
    assert result["selected_approach"] == approach, result
    assert result["golden_model_match"] is True, result
    assert result["hit_set_mismatches"] == 0, result
    if expected_count is not None:
        assert len(result["matches"]) == expected_count, result
    return result


def test_coalesced_searches(base_url):
    request_body = {
        "category_id": 42,
        "lanes": 8,
        "include_matches": False,
    }
    with ThreadPoolExecutor(max_workers=12) as executor:
        responses = list(
            executor.map(
                lambda _: request(base_url, "/v1/search", request_body),
                range(12),
            )
        )
    assert len({response["query_id"] for response in responses}) == 12
    assert all(response["golden_model_match"] for response in responses)
    assert all(response["matches_included"] is False for response in responses)
    assert all(response["matches"] == [] for response in responses)
    assert all(response["telemetry"]["hit_count"] == 2 for response in responses)
    assert max(
        response["telemetry"]["coalesced_batch_size"]
        for response in responses
    ) > 1, responses
    assert any(
        response["telemetry"]["coalesced_identical_query"]
        for response in responses
    ), responses
    assert any(
        response["telemetry"]["scan_reused"] for response in responses
    ), responses
    print("PASS concurrent searches: single-query responses coalesced and deduplicated")


def main():
    base_url = sys.argv[1] if len(sys.argv) > 1 else "http://127.0.0.1:18080"
    health = wait_for_health(base_url)
    assert health["dataset_loaded"] is False

    loaded = request(
        base_url,
        "/v1/load",
        {"source": "csv", "path": "data/records_components.csv"},
    )
    assert loaded["record_count"] == 29
    assert loaded["record_width_bits"] == 512

    category_hit = check_search(
        base_url,
        {
            "category_id": 1001,
            "min_price": 1.0,
            "max_price": 2.0,
            "mpn": "LM",
            "flags_value": "A5",
            "flags_mask": "FF",
            "lanes": 8,
        },
        "C",
        1,
    )
    assert category_hit["matches"][0]["record_id"] == "D001"
    print("PASS category search: approach C, one golden-model hit")

    sweep_hit = check_search(
        base_url,
        {"min_price": 1.0, "max_price": 2.0, "batch_size": 4, "lanes": 16},
        "B",
    )
    assert sweep_hit["matches"]
    print("PASS unscoped search: approach B, 16-lane hit set verified")

    unknown_category = check_search(
        base_url,
        {"category_id": 65535, "batch_size": 64, "lanes": 8},
        "A",
        0,
    )
    assert unknown_category["telemetry"]["scan_records"] == 29
    print("PASS unknown category: approach A, no false hits")

    inverted_price = check_search(
        base_url,
        {"min_price": 5.0, "max_price": 1.0, "lanes": 8},
        "A",
        0,
    )
    assert inverted_price["golden_model_match"] is True
    print("PASS inverted price bounds: golden-model zero-hit result")

    try:
        request(base_url, "/v1/search", {"approach": "A", "lanes": 8})
    except RuntimeError as error:
        assert "selected automatically" in str(error), error
    else:
        raise AssertionError("manual approach selection was not rejected")
    try:
        request(
            base_url,
            "/v1/search",
            {"queries": [{"category_id": 1001}], "lanes": 8},
        )
    except RuntimeError as error:
        assert "one query per request" in str(error), error
    else:
        raise AssertionError("multiple-query request body was not rejected")
    print("PASS automatic selection: manual approach input is rejected")

    generated = request(
        base_url,
        "/v1/load",
        {
            "source": "generate",
            "count": 58,
            "seed_path": "data/records_components.csv",
        },
    )
    assert generated["record_count"] == 58
    repeated_category = check_search(
        base_url, {"category_id": 1001, "lanes": 16}, "C", 2
    )
    assert repeated_category["telemetry"]["scan_records"] == 2
    print("PASS generated dataset: category index and 16-lane search verified")

    json_catalog = {
        "categories": [42, 43],
        "records": [
            {
                "record_id": "JSON001",
                "mpn": "JSON-DEMO",
                "sku": "A1B2C3D4",
                "category_id": 42,
                "supplier_id": 7,
                "flags_hex": "A5",
                "params": [1.5, 3.0, 4.5],
            },
            {
                "record_id": "JSON002",
                "mpn": "JSON-FAMILY",
                "sku": "A1B2C3D5",
                "category_id": 42,
                "supplier_id": 7,
                "flags_hex": "A5",
                "params": [1.5, 3.0, 4.5],
            },
        ],
    }
    with tempfile.NamedTemporaryFile(
        mode="w", encoding="utf-8", suffix=".json", prefix=".demo-api-",
        dir="data", delete=False
    ) as catalog_file:
        json.dump(json_catalog, catalog_file)
        json_path = catalog_file.name
    try:
        json_loaded = request(
            base_url,
            "/v1/load",
            {"source": "json", "path": os.path.relpath(json_path)},
        )
        assert json_loaded["record_count"] == 2
        empty_category = next(
            category
            for category in json_loaded["categories"]
            if category["category_id"] == 43
        )
        assert empty_category["start"] == empty_category["end"] == 2
        json_hit = check_search(
            base_url, {"category_id": 42, "lanes": 8}, "C", 2
        )
        assert [match["record_id"] for match in json_hit["matches"]] == [
            "JSON001",
            "JSON002",
        ]
        test_coalesced_searches(base_url)
        partial_sku = check_search(
            base_url,
            {"sku_prefix": "A1B2C3", "lanes": 16},
            "A",
            2,
        )
        assert "compared in the RTL" in partial_sku["selection_reason"]
        explicit_sku_mask = check_search(
            base_url,
            {
                "sku_query": "A1B2C3D0",
                "sku_mask": "FFFFFFF0",
                "lanes": 8,
            },
            "A",
            2,
        )
        assert len(explicit_sku_mask["matching_indices"]) == 2
        empty_hit = check_search(
            base_url, {"category_id": 43, "lanes": 16}, "C", 0
        )
        assert empty_hit["telemetry"]["scan_records"] == 0
    finally:
        os.unlink(json_path)
    print("PASS JSON catalog: category index and search verified")
    print("PASS demo API smoke test: all responses report zero hit-set mismatches")


if __name__ == "__main__":
    main()
