#!/bin/sh
set -eu

# Fetches only the exact frozen base model and vocabulary already described by
# models/finbert/manifest.json, then derives the serving graph with the checked-in
# C++ utility. Every input/output is hash-checked before it is installed. Existing
# correct files are reused; mismatched files are never overwritten.

backend_root=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
model_dir=${ARRAKIS_FINBERT_DIR:-"$backend_root/models/finbert"}
revision=5459c7bf307c4948a2c697ba7a4cd94e13fa04b4
base_sha=4a8d58ba2f8d74c7fca30fdb49fbbe367b64760104b64e8623e896a007229a6e
vocab_sha=07eced375cec144d27c900241f3e339478dec958f92fddbc551f295c992038a3
pooled_sha=c7f8304257b2a587d9d9b348410b3809cc9403da909cc0331a63294426e4205a
onnx_proto_sha=f5996bda8d5c46d29e9ea5dd5f56465dfa7e98c22cb31529ebcbce7cbe9bbaba

checksum() {
    if command -v sha256sum >/dev/null 2>&1; then
        sha256sum "$1" | awk '{print $1}'
    else
        shasum -a 256 "$1" | awk '{print $1}'
    fi
}

verify_or_fail() {
    file=$1
    expected=$2
    actual=$(checksum "$file")
    if [ "$actual" != "$expected" ]; then
        echo "Checksum mismatch for $file: expected $expected, got $actual" >&2
        exit 1
    fi
}

mkdir -p "$model_dir"
work=$(mktemp -d "$model_dir/.bootstrap.XXXXXX")
trap 'rm -rf "$work"' EXIT HUP INT TERM

base_path="$model_dir/model.onnx"
vocab_path="$model_dir/vocab.txt"
pooled_path="$model_dir/model_with_pooled_embedding.onnx"

for existing in "$base_path" "$vocab_path" "$pooled_path"; do
    if [ -f "$existing" ]; then
        case "$existing" in
            "$base_path") verify_or_fail "$existing" "$base_sha" ;;
            "$vocab_path") verify_or_fail "$existing" "$vocab_sha" ;;
            "$pooled_path") verify_or_fail "$existing" "$pooled_sha" ;;
        esac
    fi
done

download_if_missing() {
    destination=$1
    expected=$2
    url=$3
    staged=$4
    if [ -f "$destination" ]; then
        cp "$destination" "$staged"
    else
        curl --fail --location --retry 4 --retry-delay 2 --retry-all-errors \
            --silent --show-error "$url" --output "$staged"
        verify_or_fail "$staged" "$expected"
    fi
}

if [ ! -f "$base_path" ]; then
    download_if_missing "$base_path" "$base_sha" \
        "https://huggingface.co/Xenova/finbert/resolve/$revision/onnx/model.onnx" \
        "$work/model.onnx"
fi
if [ ! -f "$vocab_path" ]; then
    download_if_missing "$vocab_path" "$vocab_sha" \
        "https://huggingface.co/Xenova/finbert/resolve/$revision/vocab.txt" \
        "$work/vocab.txt"
fi

if [ ! -f "$pooled_path" ]; then
    if ! command -v protoc >/dev/null 2>&1 || ! command -v pkg-config >/dev/null 2>&1; then
        echo "Need protoc, pkg-config, a C++20 compiler, and protobuf development files to derive pooled graph." >&2
        exit 2
    fi
    proto="$work/onnx-ml.proto"
    curl --fail --location --retry 4 --retry-delay 2 --retry-all-errors \
        --silent --show-error \
        'https://raw.githubusercontent.com/onnx/onnx/v1.22.0/onnx/onnx-ml.proto' \
        --output "$proto"
    verify_or_fail "$proto" "$onnx_proto_sha"
    mkdir -p "$work/generated/onnx"
    protoc --proto_path="$work" --cpp_out="$work/generated/onnx" "$proto"
    c++ -std=c++20 -O2 -I"$work/generated" \
        "$backend_root/tools/add_onnx_pooled_output.cpp" \
        "$work/generated/onnx/onnx-ml.pb.cc" \
        $(pkg-config --cflags --libs protobuf) \
        -o "$work/add_onnx_pooled_output"
    model_input="$base_path"
    if [ ! -f "$model_input" ]; then model_input="$work/model.onnx"; fi
    "$work/add_onnx_pooled_output" "$model_input" "$work/model_with_pooled_embedding.onnx"
    verify_or_fail "$work/model_with_pooled_embedding.onnx" "$pooled_sha"
fi

# Validate every staged artifact before installing any missing file. Partial installs
# are safe to resume: the next invocation re-verifies existing paths and installs only
# missing, matching artifacts.
if [ -f "$base_path" ]; then verify_or_fail "$base_path" "$base_sha"; else verify_or_fail "$work/model.onnx" "$base_sha"; fi
if [ -f "$vocab_path" ]; then verify_or_fail "$vocab_path" "$vocab_sha"; else verify_or_fail "$work/vocab.txt" "$vocab_sha"; fi
if [ -f "$pooled_path" ]; then verify_or_fail "$pooled_path" "$pooled_sha"; else verify_or_fail "$work/model_with_pooled_embedding.onnx" "$pooled_sha"; fi

if [ ! -f "$base_path" ]; then mv "$work/model.onnx" "$base_path"; fi
if [ ! -f "$vocab_path" ]; then mv "$work/vocab.txt" "$vocab_path"; fi
if [ ! -f "$pooled_path" ]; then mv "$work/model_with_pooled_embedding.onnx" "$pooled_path"; fi

echo "FinBERT base, vocabulary, and pooled graph verified at $model_dir"
