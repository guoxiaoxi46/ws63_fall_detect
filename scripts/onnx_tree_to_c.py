#!/usr/bin/env python3
import argparse
import os
from collections import defaultdict

import onnx


MODE_LEAF = 0
MODE_BRANCH_LT = 1


def fmt_list(values, per_line=12):
    out = []
    for i in range(0, len(values), per_line):
        out.append(", ".join(values[i : i + per_line]))
    return ",\n    ".join(out)


def main():
    parser = argparse.ArgumentParser(description="Convert ONNX TreeEnsembleClassifier to C source")
    parser.add_argument("--model", required=True, help="Path to ONNX model")
    parser.add_argument("--out-c", required=True, help="Output C file")
    parser.add_argument("--out-h", required=True, help="Output header file")
    args = parser.parse_args()

    model = onnx.load(args.model)
    if len(model.graph.node) != 1 or model.graph.node[0].op_type != "TreeEnsembleClassifier":
        raise ValueError("Only single-node TreeEnsembleClassifier ONNX models are supported")

    node = model.graph.node[0]
    attrs = {a.name: a for a in node.attribute}

    def get_ints(name):
        return list(attrs[name].ints)

    def get_floats(name):
        return list(attrs[name].floats)

    def get_strings(name):
        return [s.decode("utf-8") for s in attrs[name].strings]

    input_dims = [d.dim_value for d in model.graph.input[0].type.tensor_type.shape.dim]
    feature_count = int(input_dims[1]) if len(input_dims) > 1 and input_dims[1] > 0 else 0

    nodes_treeids = [int(x) for x in get_ints("nodes_treeids")]
    nodes_nodeids = [int(x) for x in get_ints("nodes_nodeids")]
    nodes_featureids = [int(x) for x in get_ints("nodes_featureids")]
    nodes_values = [float(x) for x in get_floats("nodes_values")]
    nodes_truenodeids = [int(x) for x in get_ints("nodes_truenodeids")]
    nodes_falsenodeids = [int(x) for x in get_ints("nodes_falsenodeids")]
    nodes_modes = get_strings("nodes_modes")
    nodes_mvtt = [int(x) for x in get_ints("nodes_missing_value_tracks_true")]

    class_treeids = [int(x) for x in get_ints("class_treeids")]
    class_nodeids = [int(x) for x in get_ints("class_nodeids")]
    class_ids = [int(x) for x in get_ints("class_ids")]
    class_weights = [float(x) for x in get_floats("class_weights")]

    base_values = get_floats("base_values")
    base_score = float(base_values[0]) if base_values else 0.0

    if attrs.get("post_transform") is not None and attrs["post_transform"].s:
        post_transform = attrs["post_transform"].s.decode("utf-8")
        if post_transform != "LOGISTIC":
            raise ValueError(f"Unsupported post_transform: {post_transform}")

    if any(cid != 0 for cid in class_ids):
        raise ValueError("This generator currently supports binary models encoded with class_ids all 0")

    node_count = len(nodes_treeids)
    tree_count = max(nodes_treeids) + 1

    # Ensure we can index nodes by (tree_start + node_id).
    tree_start = [None] * tree_count
    for i, t in enumerate(nodes_treeids):
        if tree_start[t] is None:
            tree_start[t] = i

    for t in range(tree_count):
        if tree_start[t] is None:
            raise ValueError(f"Missing tree id {t}")

    for i, (t, nid) in enumerate(zip(nodes_treeids, nodes_nodeids)):
        if tree_start[t] + nid != i:
            raise ValueError("Node layout is not contiguous by (tree_start + node_id)")

    # leaf score per node index for class 1 logit (binary shortcut form)
    leaf_score = [0.0] * node_count
    for t, nid, cid, w in zip(class_treeids, class_nodeids, class_ids, class_weights):
        if cid != 0:
            continue
        idx = tree_start[t] + nid
        leaf_score[idx] += w

    node_mode = []
    for m in nodes_modes:
        if m == "LEAF":
            node_mode.append(MODE_LEAF)
        elif m == "BRANCH_LT":
            node_mode.append(MODE_BRANCH_LT)
        else:
            raise ValueError(f"Unsupported node mode: {m}")

    h_text = f"""#ifndef XGB_MODEL_H\n#define XGB_MODEL_H\n\n#ifdef __cplusplus\nextern \"C\" {{\n#endif\n\n#define XGB_FEATURE_COUNT {feature_count}\n\nfloat xgb_predict_score(const float *features);\nvoid xgb_predict_proba(const float *features, float *prob0, float *prob1);\nint xgb_predict_label(const float *features);\n\n#ifdef __cplusplus\n}}\n#endif\n\n#endif\n"""

    c_text = f"""#include \"xgb_model.h\"\n\n#include <math.h>\n\n#define XGB_TREE_COUNT {tree_count}\n#define XGB_NODE_COUNT {node_count}\n\n#define NODE_MODE_LEAF 0\n#define NODE_MODE_BRANCH_LT 1\n\nstatic const int XGB_TREE_START[XGB_TREE_COUNT] = {{\n    {fmt_list([str(x) for x in tree_start], per_line=16)}\n}};\n\nstatic const unsigned char XGB_NODE_MODE[XGB_NODE_COUNT] = {{\n    {fmt_list([str(x) for x in node_mode], per_line=24)}\n}};\n\nstatic const int XGB_NODE_FEATURE[XGB_NODE_COUNT] = {{\n    {fmt_list([str(x) for x in nodes_featureids], per_line=16)}\n}};\n\nstatic const float XGB_NODE_VALUE[XGB_NODE_COUNT] = {{\n    {fmt_list([repr(x) + 'f' for x in nodes_values], per_line=8)}\n}};\n\nstatic const int XGB_NODE_TRUE[XGB_NODE_COUNT] = {{\n    {fmt_list([str(x) for x in nodes_truenodeids], per_line=16)}\n}};\n\nstatic const int XGB_NODE_FALSE[XGB_NODE_COUNT] = {{\n    {fmt_list([str(x) for x in nodes_falsenodeids], per_line=16)}\n}};\n\nstatic const unsigned char XGB_NODE_MISSING_TRUE[XGB_NODE_COUNT] = {{\n    {fmt_list([str(x) for x in nodes_mvtt], per_line=24)}\n}};\n\nstatic const float XGB_LEAF_SCORE[XGB_NODE_COUNT] = {{\n    {fmt_list([repr(x) + 'f' for x in leaf_score], per_line=8)}\n}};\n\nstatic float xgb_sigmoid(float x)\n{{
    if (x >= 0.0f) {{
        float z = expf(-x);
        return 1.0f / (1.0f + z);
    }}
    float z = expf(x);
    return z / (1.0f + z);
}}
\nfloat xgb_predict_score(const float *features)\n{{
    float score = {repr(base_score)}f;
    for (int t = 0; t < XGB_TREE_COUNT; ++t) {{
        int idx = XGB_TREE_START[t];
        while (1) {{
            if (XGB_NODE_MODE[idx] == NODE_MODE_LEAF) {{
                score += XGB_LEAF_SCORE[idx];
                break;
            }}
            int fid = XGB_NODE_FEATURE[idx];
            float v = features[fid];
            int take_true;
            if (isnan(v)) {{
                take_true = XGB_NODE_MISSING_TRUE[idx] ? 1 : 0;
            }} else {{
                take_true = (v < XGB_NODE_VALUE[idx]) ? 1 : 0;
            }}
            int next_id = take_true ? XGB_NODE_TRUE[idx] : XGB_NODE_FALSE[idx];
            idx = XGB_TREE_START[t] + next_id;
        }}
    }}
    return score;
}}
\nvoid xgb_predict_proba(const float *features, float *prob0, float *prob1)\n{{
    float s = xgb_predict_score(features);
    float p1 = xgb_sigmoid(s);
    if (prob1 != 0) {{
        *prob1 = p1;
    }}
    if (prob0 != 0) {{
        *prob0 = 1.0f - p1;
    }}
}}
\nint xgb_predict_label(const float *features)\n{{
    float p0 = 0.0f;
    float p1 = 0.0f;
    xgb_predict_proba(features, &p0, &p1);
    return (p1 >= p0) ? 1 : 0;
}}
"""

    os.makedirs(os.path.dirname(args.out_h), exist_ok=True)
    os.makedirs(os.path.dirname(args.out_c), exist_ok=True)
    with open(args.out_h, "w", encoding="utf-8") as f:
        f.write(h_text)
    with open(args.out_c, "w", encoding="utf-8") as f:
        f.write(c_text)

    print(f"Generated: {args.out_h}")
    print(f"Generated: {args.out_c}")
    print(f"Trees: {tree_count}, Nodes: {node_count}, Features: {feature_count}")


if __name__ == "__main__":
    main()
