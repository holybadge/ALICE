"""Check labeled top-k results against a real, already indexed ALICE test catalog."""
import argparse
import json
import os
import subprocess
from pathlib import Path


def check_case(case, hits, k):
    expected = case["expectedImageIds"]
    if not isinstance(expected, list) or not expected or not all(
        isinstance(item, str) and item for item in expected
    ):
        raise ValueError("expectedImageIds must be a nonempty list of image IDs")
    ids = [hit["image"]["imageId"] for hit in hits[:k]]
    rank = next((i for i, item in enumerate(ids, 1) if item in expected), None)
    return {"rank": rank, "returned": len(ids), "passed": rank is not None}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for key in ("backend", "database", "model-root", "cases"):
        parser.add_argument("--" + key, required=True, type=Path)
    for key in ("model", "revision"):
        parser.add_argument("--" + key, required=True)
    parser.add_argument("--top-k", type=int, default=5)
    args = parser.parse_args()
    cases = json.loads(args.cases.read_text(encoding="utf-8"))
    if not isinstance(cases, list) or not cases or not 1 <= args.top_k <= 100:
        parser.error("provide a nonempty case list and top-k in [1,100]")
    base = [str(args.backend.resolve(strict=True)), "--database",
            str(args.database.resolve(strict=True)), "--cli", "embeddings",
            "search", "--model", args.model, "--revision", args.revision,
            "--limit", str(args.top_k)]
    env = {**os.environ, "TAGGER_MODEL_ROOT": str(args.model_root.resolve(strict=True))}
    results = []
    for i, case in enumerate(cases):
        query = []
        if case.get("text"):
            query += ["--text", case["text"]]
        if case.get("referenceImage"):
            path = args.cases.parent / case["referenceImage"]
            query += ["--reference-image", str(path.resolve(strict=True))]
        if not query:
            parser.error(f"case {i + 1} requires text or referenceImage")
        if case.get("collection"):
            query += ["--collection", case["collection"]]
        raw = subprocess.check_output(base + query, timeout=180, env=env)
        hits = json.loads(raw)["result"]["hits"]
        results.append({"case": i + 1, **check_case(case, hits, args.top_k)})
    print(json.dumps({"model": args.model, "revision": args.revision,
                      "topK": args.top_k, "cases": results}))
    return int(not all(result["passed"] for result in results))


if __name__ == "__main__":
    raise SystemExit(main())
