#!/usr/bin/env python3
"""Exercise a real CPU inference job through an isolated NDJSON sidecar."""

import json
import os
from pathlib import Path
import struct
import subprocess
import sys
import time
import uuid
import zlib

from prepare_model_package import prepare_package


def varint(n):
    return bytes([(n & 127) | 128]) + varint(n >> 7) if n > 127 else bytes([n])


def integer(field, n):
    return varint(field << 3) + varint(n)


def blob(field, value):
    if isinstance(value, str):
        value = value.encode()
    return varint((field << 3) | 2) + varint(len(value)) + value


def tensor_info(name, shape):
    dimensions = b"".join(blob(1, integer(1, dim)) for dim in shape)
    return blob(1, name) + blob(2, blob(1, integer(1, 1) + blob(2, dimensions)))


def make_model():
    # ONNX ModelProto: NHWC float input and a single general-tag score of 0.9.
    # A synthetic fixture, not a downloaded model or a fake worker.
    node = blob(1, "score") + blob(2, "tags") + blob(4, "Identity")
    score = integer(1, 1) * 2 + integer(2, 1) + blob(8, "score")
    score += blob(9, struct.pack("<f", 0.9))
    graph = blob(1, node) + blob(2, "release_smoke") + blob(5, score)
    graph += blob(11, tensor_info("image", [1, 4, 4, 3]))
    graph += blob(12, tensor_info("tags", [1, 1]))
    return integer(1, 7) + blob(7, graph) + blob(8, integer(2, 13))


def fixture(root):
    model = root / "source.onnx"
    model.write_bytes(make_model())
    csv = root / "tags.csv"
    csv.write_text("tag_id,name,category,count\n1,smoke_result,0,1\n", encoding="utf-8")
    prepare_package(
        output_root=root / "models", model_id="release-smoke", semantic_model=model,
        source_artifact=model, vocabulary=csv, vocabulary_id="release-smoke-vocab",
        width=4, height=4, mode="copy",
    )
    def png_chunk(kind, data):
        return struct.pack(">I", len(data)) + kind + data + struct.pack(">I", zlib.crc32(kind + data))

    image = root / "sample.png"
    pixels = (b"\x00" + bytes([64, 128, 255]) * 4) * 4
    image.write_bytes(
        b"\x89PNG\r\n\x1a\n"
        + png_chunk(b"IHDR", struct.pack(">IIBBBBB", 4, 4, 8, 2, 0, 0, 0))
        + png_chunk(b"IDAT", zlib.compress(pixels))
        + png_chunk(b"IEND", b"")
    )
    return image


def run(root, command):
    image = fixture(root)
    env = dict(os.environ, TAGGER_REQUIRE_ISOLATED_INFERENCE_WORKER="1",
               TAGGER_MODEL_ROOT=str(root / "models"))
    args = [*command, "--database", str(root / "worker.sqlite3")]
    help_text = subprocess.check_output([*command, "--help"], text=True, env=env, timeout=15)
    if "alice-gallery --database" not in help_text:
        raise RuntimeError("packaged CLI help missing usage")
    query = json.loads(subprocess.check_output(
        [*args, "images", "query", "--limit", "1"], text=True, env=env, timeout=15,
    ))
    if not query.get("ok") or query.get("command") != "images query":
        raise RuntimeError(f"packaged CLI query failed: {query}")

    with subprocess.Popen([*args, "--stdio"], stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                          text=True, env=env) as proc:
        request_id = 0

        def rpc(method, **params):
            nonlocal request_id
            request_id += 1
            req = dict(v=1, id=f"00000000-0001-7000-8000-{request_id:012x}",
                       method=method, params=params)
            proc.stdin.write(json.dumps(req) + "\n")
            proc.stdin.flush()
            while True:
                line = proc.stdout.readline()
                if not line:
                    raise RuntimeError(f"backend closed stdout during {method}")
                reply = json.loads(line)
                if "event" not in reply:
                    break
            if reply.get("id") != req["id"] or not reply.get("ok"):
                raise RuntimeError(f"{method} failed: {reply}")
            return reply["result"]

        try:
            health = rpc("health")
            if health.get("status") != "ok" or not any(
                b["id"] == "onnxCpu" and b["available"] for b in health["inferenceBackends"]
            ):
                raise RuntimeError(f"packaged CPU runtime unavailable: {health}")
            models = rpc("models.list")["models"]
            revision = next(model["revision"] for model in models if model["modelId"] == "release-smoke")
            now = int(time.time() * 1000)
            imported = rpc("images.importFiles", schemaVersion=1, paths=[str(image)], importedAt=now)
            if imported["imported"] != 1:
                raise RuntimeError(f"fixture image import failed: {imported}")
            image_id = imported["items"][0]["imageId"]
            random = uuid.uuid4().hex
            job_id = f"{now >> 16:08x}-{now & 65535:04x}-7{random[:3]}-8{random[3:6]}-{random[6:18]}"
            job = rpc("inference.create", schemaVersion=1, id=job_id, imageIds=[image_id],
                      modelId="release-smoke", revision=revision, backend="onnxCpu", createdAt=now)["job"]
            job_id = job["id"]
            deadline = time.monotonic() + 30
            while job["status"] in {"queued", "running"} and time.monotonic() < deadline:
                time.sleep(0.1)
                jobs = rpc("jobs.list", schemaVersion=1, limit=20)["jobs"]
                job = next(item for item in jobs if item["id"] == job_id)
            if job["status"] != "succeeded" or job["payload"]["selectedBackend"] != "onnxCpu":
                raise RuntimeError(f"supervised CPU job failed or timed out: {job}")
            details = rpc("images.tags.get", schemaVersion=1, imageId=image_id)
            if not any(t["name"] == "smoke_result" for t in details["effectiveTags"]):
                raise RuntimeError(f"CPU result tag was not persisted: {details}")
        finally:
            proc.stdin.close()
            try:
                proc.wait(timeout=10)
            except subprocess.TimeoutExpired:
                proc.kill()
                raise
        if proc.returncode:
            raise RuntimeError(f"sidecar exited with status {proc.returncode}")


if __name__ == "__main__":
    run(Path(sys.argv[1]).resolve(), sys.argv[2:])
    print("CLI help/query and isolated CPU inference passed.")
