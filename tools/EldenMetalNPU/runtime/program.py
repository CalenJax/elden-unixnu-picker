# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Build ordinary FP16 ML Programs for Standard.mm with coremltools 9."""
from pathlib import Path

import coremltools as ct
from coremltools.converters.mil import Builder as mb
from coremltools.converters.mil.mil import types


def emit(side, dest, rectangular=False):
    rows = side // 2 if rectangular else side
    prefix = "r" if rectangular else "f"
    specs = [mb.TensorSpec(shape=(h, side), dtype=types.fp16) for h in (rows, side)]

    @mb.program(input_specs=specs, opset_version=ct.target.macOS14)
    def mat(left, right):
        return mb.matmul(x=left, y=right, name="product")

    model = ct.convert(mat, source="milinternal", convert_to="mlprogram",
                       minimum_deployment_target=ct.target.macOS14, skip_model_load=True)
    model.save(str(dest / f"{prefix}{side}.mlpackage"))


if __name__ == "__main__":
    directory = Path(__file__).resolve().parent.parent / "build"
    directory.mkdir(exist_ok=True)
    for n in (1024, 1536, 2048):
        emit(n, directory)
        emit(n, directory, rectangular=True)
