# FinBERT artifact provenance and contract

The repository manifest pins the exact base ONNX graph and vocabulary by SHA-256. A fresh local
checkout can fetch those artifacts from the immutable Xenova/finbert revision and derive the serving
graph with the repository's C++ utility:

```sh
backend/scripts/bootstrap_finbert_assets.sh
```

The bootstrap script verifies the downloaded base graph and vocabulary, the pinned ONNX v1.22.0
protobuf schema used to build the converter, and the exact derived graph hash. It does not overwrite
existing files: already-present artifacts must match the manifest; mismatches fail closed. The
script requires `curl`, a C++20 compiler, `protoc`, `pkg-config`, and protobuf development files.
Set `ARRAKIS_FINBERT_DIR` to choose a different local artifact directory.

Sources and pins:

- Base graph and vocabulary: [Xenova/finbert at commit
  `5459c7bf307c4948a2c697ba7a4cd94e13fa04b4`](https://huggingface.co/Xenova/finbert/tree/5459c7bf307c4948a2c697ba7a4cd94e13fa04b4).
- Base model lineage: [ProsusAI/finbert](https://huggingface.co/ProsusAI/finbert). Its model card declares
  the weights under CC-BY-NC-SA-4.0. That license is noncommercial and requires share-alike for
  adaptations. This repository does not assert commercial-use permission or a right to redistribute
  the model artifacts; users must check whether their intended use is permitted.
- Converter schema: [ONNX `onnx-ml.proto` v1.22.0](https://raw.githubusercontent.com/onnx/onnx/v1.22.0/onnx/onnx-ml.proto),
  verified by the SHA-256 constant in the script. ONNX is Apache-2.0 licensed.

The model accepts `input_ids`, `attention_mask`, and optional `token_type_ids`; output 0 is three
logits in positive, negative, neutral order. The derived serving graph exposes output 1 as a
`[batch, 768]` attention-mask mean-pooled final hidden state named `pooled_embedding`. The service
uses the pooled graph and vocabulary. The logits-only graph is not required in the runtime image.
