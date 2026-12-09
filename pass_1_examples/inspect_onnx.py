"""Read tensor shapes and connections from the audited QONNX export."""

import argparse
from pathlib import Path

import onnx

EXPORT = Path("F:/DEV/FINN-Replay/repo/dataflow/builds/replay_cpu_export_20261201_163818_618/outputs")
MODEL = EXPORT / "quantEnet_S12_dense_512_bilinear_int8_maxfps_v1_ft15ep_u8in.onnx"
FIRST_BLOCK = ("Conv_0", "MaxPool_0", "Concat_0")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--model", type=Path, default=MODEL)
    parser.add_argument("node", nargs="*", help="Node names to inspect. Defaults to the first block.")
    args = parser.parse_args()

    graph = onnx.load(args.model, load_external_data=False).graph
    values = {item.name: item.type.tensor_type for item in (*graph.input, *graph.output, *graph.value_info)}
    initializers = {item.name: item for item in graph.initializer}
    producers = {output: node.name or node.op_type for node in graph.node for output in node.output}
    annotations = {
        item.tensor_name: next(
            (entry.value for entry in item.quant_parameter_tensor_names if entry.key == "finn_datatype"),
            None,
        )
        for item in graph.quantization_annotation
    }

    def tensor(name):
        if name in initializers:
            item = initializers[name]
            return f"{name} {onnx.TensorProto.DataType.Name(item.data_type)} {list(item.dims)} (stored parameter)"
        value = values.get(name)
        if value is None:
            return name
        shape = [dim.dim_value if dim.HasField("dim_value") else dim.dim_param or "?" for dim in value.shape.dim]
        annotation = annotations.get(name)
        suffix = f" (FINN annotation {annotation})" if annotation else ""
        return f"{name} {onnx.TensorProto.DataType.Name(value.elem_type)} {shape}{suffix}"

    print(args.model.name)
    print(f"{len(graph.node)} operations")
    for role, ports in (("Input", graph.input), ("Output", graph.output)):
        for port in ports:
            print(f"{role:<6} {tensor(port.name)}")

    nodes = {node.name: node for node in graph.node if node.name}
    for name in args.node or FIRST_BLOCK:
        if name not in nodes:
            parser.error(f"Node {name!r} is missing from this graph")
        node = nodes[name]
        print(f"\n{node.name} ({node.op_type})")
        for key in node.input:
            origin = f" <- {producers[key]}" if key in producers else ""
            print(f"  in  {tensor(key)}{origin}")
        for key in node.output:
            print(f"  out {tensor(key)}")


if __name__ == "__main__":
    main()
