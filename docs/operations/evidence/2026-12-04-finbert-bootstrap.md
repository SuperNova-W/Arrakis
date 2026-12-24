# FinBERT asset bootstrap evidence (2026-12-04)

The checked-in bootstrap script pins the public Xenova/finbert export to revision
`5459c7bf307c4948a2c697ba7a4cd94e13fa04b4`, downloads the logits graph and WordPiece vocabulary,
and derives the pooled-embedding graph with the checked-in C++ utility. It also pins the
`onnx-ml.proto` schema from ONNX v1.22.0 and verifies its hash before generating the protobuf C++
source.

The existing local artifacts matched their manifest hashes:

| Artifact | SHA-256 |
|---|---|
| `model.onnx` | `4a8d58ba2f8d74c7fca30fdb49fbbe367b64760104b64e8623e896a007229a6e` |
| `vocab.txt` | `07eced375cec144d27c900241f3e339478dec958f92fddbc551f295c992038a3` |
| `model_with_pooled_embedding.onnx` | `c7f8304257b2a587d9d9b348410b3809cc9403da909cc0331a63294426e4205a` |
| ONNX v1.22.0 `onnx-ml.proto` | `f5996bda8d5c46d29e9ea5dd5f56465dfa7e98c22cb31529ebcbce7cbe9bbaba` |

The C++ converter was built locally with Apple Clang 21.0.0, `protoc` 36.2 and protobuf 36.2.0;
running it on the pinned base graph reproduced the exact pooled graph SHA-256 above. The normal
bootstrap command passed using the already-present, hash-matching assets. A negative check pointed
`ARRAKIS_FINBERT_DIR` at a temporary directory containing a deliberately mismatched `model.onnx`;
the script failed before network access and left that file unchanged. The bootstrap refuses to
replace mismatched existing artifacts and stages downloads/derived files before installing them.
An independent clean-derivation branch used a temporary directory with only hash-matching base and
vocabulary files and no pooled graph; the script fetched the pinned schema, compiled the C++ utility,
and recreated the expected pooled hash successfully. Production model files were not changed.

The exact model license provenance is documented in
[`backend/models/finbert/README.md`](../../../backend/models/finbert/README.md): ProsusAI/FinBERT's
model card declares CC-BY-NC-SA-4.0. This is not a grant of commercial-use or redistribution rights.
