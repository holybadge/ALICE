#!/usr/bin/env python3
import argparse
from pathlib import Path

import onnx
from onnxconverter_common import float16


def parse_args() -> argparse.Namespace:
    parser = argparse.ArgumentParser(
        description="Convert an ONNX model to FP16 while keeping FP32 model I/O."
    )
    parser.add_argument("input", type=Path)
    parser.add_argument("output", type=Path)
    return parser.parse_args()


def main() -> None:
    args = parse_args()
    args.output.parent.mkdir(parents=True, exist_ok=True)

    model = onnx.load(args.input, load_external_data=True)
    converted = float16.convert_float_to_float16(
        model,
        keep_io_types=True,
        disable_shape_infer=True,
    )
    onnx.save_model(converted, args.output)
    onnx.checker.check_model(args.output)

    input_mib = args.input.stat().st_size / (1024 * 1024)
    output_mib = args.output.stat().st_size / (1024 * 1024)
    print(f"Converted {input_mib:.1f} MiB -> {output_mib:.1f} MiB: {args.output}")


if __name__ == "__main__":
    main()
