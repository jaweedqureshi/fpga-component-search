#!/usr/bin/env python3

import argparse
import json
import os
import tempfile
from pathlib import Path


ROOT = Path(__file__).resolve().parents[1]
CATEGORY_WEIGHTS = (
    (1101, 120, "MCU"),
    (1102, 80, "MCU"),
    (1103, 60, "SEN"),
    (1104, 50, "SEN"),
    (1105, 40, "PWR"),
    (1106, 30, "RES"),
    (1107, 25, "CON"),
    (1108, 20, "MCU"),
    (1110, 15, "RES"),
    (1111, 10, "PWR"),
    (1112, 7, "SEN"),
    (1113, 5, "CON"),
    (1114, 3, "MCU"),
    (1115, 2, "PWR"),
    (1116, 1, "RES"),
    (1117, 1, "SEN"),
    (1118, 1, "CON"),
    (1119, 1, "MCU"),
    (1120, 1, "MIX"),
    (1121, 28, "MIX"),
)
EMPTY_CATEGORY = 1099
DUAL_HIT_ORDINALS = frozenset((42, 99))
WEIGHT_TOTAL = sum(weight for _, weight, _ in CATEGORY_WEIGHTS)


def distribute_records(count):
    allocations = []
    allocated = 0
    for category_id, weight, family in CATEGORY_WEIGHTS:
        numerator = count * weight
        base, remainder = divmod(numerator, WEIGHT_TOTAL)
        allocations.append(
            {
                "category_id": category_id,
                "family": family,
                "count": base,
                "remainder": remainder,
            }
        )
        allocated += base

    leftovers = count - allocated
    ranked = sorted(
        range(len(allocations)),
        key=lambda index: (
            -allocations[index]["remainder"],
            allocations[index]["category_id"],
        ),
    )
    for index in ranked[:leftovers]:
        allocations[index]["count"] += 1
    return allocations


def make_catalog(count):
    records = []
    ordinal = 0
    categories = [EMPTY_CATEGORY]
    for bucket in distribute_records(count):
        category_id = bucket["category_id"]
        categories.append(category_id)
        for _ in range(bucket["count"]):
            family = bucket["family"]
            mpn = (
                f"DUAL-{ordinal:08d}"
                if ordinal in DUAL_HIT_ORDINALS
                else f"{family}-{ordinal:010d}"
            )
            price = 0.25 + ((ordinal * 37) % 50000) / 100.0
            voltage = 1.0 + ((ordinal * 13 + category_id) % 480) / 10.0
            metric = 1.0 + ((ordinal * 19 + category_id) % 10000)
            records.append(
                {
                    "record_id": f"B{ordinal:08d}",
                    "mpn": mpn,
                    "sku": f"{0x50000000 + ordinal:08X}",
                    "category_id": category_id,
                    "supplier_id": (ordinal % 32) + 1,
                    "flags_hex": f"{ordinal % 256:02X}".rjust(36, "0"),
                    "params": [round(price, 2), round(voltage, 1), metric],
                }
            )
            ordinal += 1
    return {"categories": categories, "records": records}


def main():
    parser = argparse.ArgumentParser(
        description="Generate a reproducible synthetic component catalog."
    )
    parser.add_argument(
        "--count",
        type=int,
        default=50000,
        help="number of records (1-100000; the demo engine supports up to 100000)",
    )
    parser.add_argument("--output", type=Path)
    args = parser.parse_args()
    if not 1 <= args.count <= 100000:
        parser.error("--count must be between 1 and 100000")

    output = args.output or ROOT / "data" / f"catalog_{args.count}.json"
    if not output.is_absolute():
        output = ROOT / output
    output.parent.mkdir(parents=True, exist_ok=True)
    catalog = make_catalog(args.count)

    fd, temporary_name = tempfile.mkstemp(
        prefix=f".{output.name}.", suffix=".tmp", dir=output.parent
    )
    try:
        with os.fdopen(fd, "w", encoding="utf-8") as destination:
            json.dump(catalog, destination, separators=(",", ":"), sort_keys=True)
            destination.write("\n")
        os.replace(temporary_name, output)
    except Exception:
        if os.path.exists(temporary_name):
            os.unlink(temporary_name)
        raise

    print(
        f"Generated {args.count:,} deterministic records "
        f"({len(catalog['categories']) - 1} populated categories, "
        f"empty category {EMPTY_CATEGORY}) at {output}"
    )


if __name__ == "__main__":
    main()
