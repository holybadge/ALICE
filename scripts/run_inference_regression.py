#!/usr/bin/env python3
"""Run model fidelity checks against the versioned local sample manifest."""

from __future__ import annotations

import argparse
import json
import subprocess
import sys
import tempfile
from pathlib import Path
from typing import Any

if __package__:
    from . import regression_samples as fixtures
else:
    import regression_samples as fixtures

REPO_DIR = Path(__file__).resolve().parent.parent
DEFAULT_MANIFEST = REPO_DIR / "tests" / "regression" / "samples-v1.json"
DEFAULT_POLICY = REPO_DIR / "tests" / "regression" / "eva02-fp16-policy-v1.json"


def parse_args() -> argparse.Namespace:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--manifest", type=Path, default=DEFAULT_MANIFEST)
    parser.add_argument("--policy", type=Path, default=DEFAULT_POLICY)
    parser.add_argument("--root", type=fixtures.parse_root, action="append", default=[], metavar="NAME=PATH")
    parser.add_argument(
        "--compare-binary",
        type=Path,
        default=REPO_DIR / "build" / "linux-release" / "tagger_model_compare",
    )
    parser.add_argument("--backend", choices=("cpu", "cuda"), default="cuda")
    parser.add_argument(
        "--reference-model",
        type=Path,
        default=REPO_DIR / "third_party" / "wd-eva02-large-tagger-v3" / "model.onnx",
    )
    parser.add_argument(
        "--candidate-model",
        type=Path,
        default=REPO_DIR / "build" / "models" / "wd-eva02-large-tagger-v3-fp16.onnx",
    )
    parser.add_argument(
        "--candidate-plan",
        type=Path,
        help="standalone TensorRT plan used by a TensorRT-enabled tagger_model_compare",
    )
    parser.add_argument(
        "--tags",
        type=Path,
        default=REPO_DIR / "third_party" / "wd-eva02-large-tagger-v3" / "selected_tags.csv",
    )
    parser.add_argument(
        "--output",
        type=Path,
        default=REPO_DIR / "build" / "regression" / "eva02-fp16-report.json",
    )
    parser.add_argument("--warmup", type=int, default=1)
    parser.add_argument("--repeat", type=int, default=1)
    parser.add_argument("--threads", type=int, default=0)
    parser.add_argument("--check-batch", action=argparse.BooleanOptionalAction, default=True)
    return parser.parse_args()


def load_json(path: Path) -> dict[str, Any]:
    try:
        value = json.loads(path.read_text(encoding="utf-8"))
    except FileNotFoundError as error:
        raise RuntimeError(f"file not found: {path}") from error
    except json.JSONDecodeError as error:
        raise RuntimeError(f"invalid JSON in {path}: {error}") from error
    if not isinstance(value, dict) or value.get("schemaVersion") != 1:
        raise RuntimeError(f"unsupported schemaVersion in {path}")
    return value


def validate_inputs(args: argparse.Namespace) -> None:
    if args.warmup < 0 or args.repeat < 1 or args.threads < 0:
        raise RuntimeError("warmup and threads must be non-negative; repeat must be positive")
    required = ["compare_binary", "reference_model", "tags"]
    required.append("candidate_plan" if args.candidate_plan is not None else "candidate_model")
    for name in required:
        path = getattr(args, name)
        if not path.is_file():
            raise RuntimeError(f"{name.replace('_', ' ')} not found: {path}")


def apply_policy(metrics: dict[str, Any], policy: dict[str, Any]) -> tuple[bool, list[dict[str, Any]]]:
    limits = policy.get("limits")
    if not isinstance(limits, dict) or not limits:
        raise RuntimeError("policy limits must be a non-empty object")
    checks: list[dict[str, Any]] = []
    for metric_name, raw_limit in limits.items():
        if not isinstance(raw_limit, dict):
            raise RuntimeError(f"invalid policy for {metric_name}")
        value = metrics.get(metric_name)
        if not isinstance(value, (int, float)):
            raise RuntimeError(f"compare report is missing numeric metric {metric_name}")
        if set(raw_limit) == {"maximum"}:
            threshold = raw_limit["maximum"]
            passed = value <= threshold
            operator = "maximum"
        elif set(raw_limit) == {"minimum"}:
            threshold = raw_limit["minimum"]
            passed = value >= threshold
            operator = "minimum"
        else:
            raise RuntimeError(f"{metric_name} must define exactly one of minimum or maximum")
        checks.append(
            {
                "metric": metric_name,
                "value": value,
                "operator": operator,
                "threshold": threshold,
                "passed": passed,
            }
        )
    return all(check["passed"] for check in checks), checks


def main() -> int:
    args = parse_args()
    try:
        validate_inputs(args)
        manifest = fixtures.load_manifest(args.manifest)
        policy = load_json(args.policy)
        sample_group = policy.get("sampleGroup")
        if not isinstance(sample_group, str):
            raise RuntimeError("policy sampleGroup must be a string")
        roots = fixtures.bind_roots(manifest, args.root)
        samples = fixtures.selected_samples(manifest, [sample_group])
        paths, errors = fixtures.verify_or_update(manifest, roots, samples, update=False)
        if errors:
            raise RuntimeError("\n".join(errors))

        args.output.parent.mkdir(parents=True, exist_ok=True)
        with tempfile.NamedTemporaryFile(
            prefix="tagger-compare-", suffix=".json", delete=False
        ) as temporary:
            compare_report_path = Path(temporary.name)
        command = [
            str(args.compare_binary),
            "--backend",
            args.backend,
            "--reference-model",
            str(args.reference_model),
            "--tags",
            str(args.tags),
            "--warmup",
            str(args.warmup),
            "--repeat",
            str(args.repeat),
            "--threads",
            str(args.threads),
            "--json-report",
            str(compare_report_path),
        ]
        if args.candidate_plan is not None:
            command.extend(("--candidate-plan", str(args.candidate_plan)))
        else:
            command.extend(("--candidate-model", str(args.candidate_model)))
        if args.check_batch:
            command.append("--check-batch")
        command.extend(map(str, paths))
        try:
            completed = subprocess.run(command, check=False)
            if completed.returncode != 0:
                raise RuntimeError(f"compare process failed with exit code {completed.returncode}")
            compare_report = load_json(compare_report_path)
        finally:
            compare_report_path.unlink(missing_ok=True)

        metrics = compare_report.get("metrics")
        if not isinstance(metrics, dict):
            raise RuntimeError("compare report metrics must be an object")
        passed, checks = apply_policy(metrics, policy)
        final_report = {
            "schemaVersion": 1,
            "passed": passed,
            "sampleManifest": {
                "path": str(args.manifest),
                "sha256": fixtures.sha256_file(args.manifest),
                "group": sample_group,
                "count": len(samples),
            },
            "policy": {"path": str(args.policy), "sha256": fixtures.sha256_file(args.policy)},
            "files": {
                "referenceModel": {
                    "path": str(args.reference_model),
                    "sha256": fixtures.sha256_file(args.reference_model),
                },
                "candidateModel": {
                    "path": str(args.candidate_plan or args.candidate_model),
                    "sha256": fixtures.sha256_file(args.candidate_plan or args.candidate_model),
                    "artifactType": "tensorrtPlan" if args.candidate_plan else "onnx",
                },
                "tags": {"path": str(args.tags), "sha256": fixtures.sha256_file(args.tags)},
            },
            "checks": checks,
            "comparison": compare_report,
        }
        args.output.write_text(
            json.dumps(final_report, ensure_ascii=False, indent=2) + "\n", encoding="utf-8"
        )
        print(f"Regression {'PASSED' if passed else 'FAILED'}: {args.output}")
        for check in checks:
            print(
                f"  {'PASS' if check['passed'] else 'FAIL'} {check['metric']}="
                f"{check['value']:.9g} ({check['operator']} {check['threshold']:.9g})"
            )
        return 0 if passed else 2
    except (RuntimeError, OSError) as error:
        print(f"Error: {error}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    raise SystemExit(main())
