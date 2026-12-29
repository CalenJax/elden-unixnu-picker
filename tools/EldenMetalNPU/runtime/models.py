#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Only needs the protobuf schemas from coremltools. No downloaded model."""
from pathlib import Path
import sys

def make(dest, custom):
    from coremltools.proto import Model_pb2
    model = Model_pb2.Model(specificationVersion=4)
    nn = model.neuralNetwork
    nn.arrayInputShapeMapping = 1  # EXACT_ARRAY_MAPPING
    for name in ("left", "right", "product"):
        feature = (model.description.output if name == "product" else model.description.input).add()
        feature.name = name
        array = feature.type.multiArrayType
        array.shape.extend([256, 256])
        array.dataType = 65568  # FLOAT32
    layer = nn.layers.add()
    layer.name = "gemm"
    layer.input.extend(["left", "right"])
    layer.output.append("product")
    if custom:
        layer.custom.className = "EldenHMXProduct"
    else:
        layer.batchedMatmul.SetInParent()
    dest.write_bytes(model.SerializeToString())

if __name__ == "__main__":
    folder = Path(sys.argv[1])
    folder.mkdir(exist_ok=True, parents=True)
    for name in ("standard", "custom"):
        make(folder / (name + ".mlmodel"), name == "custom")
