"""Inspect the audited FINN graphs and generated IP from inside the build container."""

from hashlib import sha256
from pathlib import Path
from xml.etree import ElementTree

from qonnx.core.modelwrapper import ModelWrapper

AUDIT = Path("/home/thelegendiv/finn/notebooks/enet/replay_runs/audit_20261201_163740_105")
EXPORT = AUDIT / "fresh_graph/quantEnet_S12_dense_512_bilinear_int8_maxfps_v1_ft15ep_u8in.onnx"


def inspect_graph(path):
    model = ModelWrapper(str(path))
    print(f"{path.name}: {len(model.graph.node)} nodes")
    for label, tensors in (("Input", model.graph.input), ("Output", model.graph.output)):
        for tensor in tensors:
            print(f"  {label} {tensor.name}: {model.get_tensor_shape(tensor.name)}")
    return {node.op_type for node in model.graph.node}


def main():
    inspect_graph(EXPORT)
    for path in (EXPORT, EXPORT.with_suffix(".onnx.data")):
        print(f"  SHA256 {path.name}: {sha256(path.read_bytes()).hexdigest()}")

    for number in range(8):
        build = "fresh-p0" if number == 0 else "fresh-p1-p7"
        partition = f"GenericPartition_{number}"
        ip_root = AUDIT / "hardware/scratch" / build / partition
        components = list(ip_root.glob("vivado_stitch_proj_*/ip/component.xml"))
        if len(components) != 1:
            raise ValueError(f"Expected one IP descriptor for {partition}, got {len(components)}")
        component = ElementTree.parse(components[0]).getroot()
        print(f"Partition {number} packaged IP: {component.findtext('{*}name')}")

        if number in (0, 7):
            models = AUDIT / "hardware/report" / build / "intermediate_models/supported_op_partitions"
            operators = inspect_graph(models / f"partition_{number}_postfifo_autosize.onnx")
            print(f"  Hardware operators: {', '.join(sorted(operators))}")


if __name__ == "__main__":
    main()
