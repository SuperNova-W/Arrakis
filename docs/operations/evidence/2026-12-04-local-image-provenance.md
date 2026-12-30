# Local container image provenance check (2026-12-04)

This is a record of inspecting the local ARM64 container images used by the Compose stack. The
Compose references now include their immutable repository digests so later pulls resolve to these
same image contents. These are local development/test images, not production deployment approvals.

| Service | Inspected image | Immutable digest | Version observed |
|---|---|---|---|
| Kafka | `bitnamilegacy/kafka:3.8` | `sha256:945bed29b8a1026d1c27fe1440ba039910746a49e7b6f17708960aed4f99157b` | 3.8.1 from image label |
| PostgreSQL | `postgres:16-alpine` | `sha256:57c72fd2a128e416c7fcc499958864df5301e940bca0a56f58fddf30ffc07777` | 16.14 from `postgres --version` |
| Prometheus | `prom/prometheus:latest` | `sha256:3c42b892cf723fa54d2f262c37a0e1f80aa8c8ddb1da7b9b0df9455a35a7f893` | 3.13.1 from `prometheus --version` |
| Grafana | `grafana/grafana:latest` | `sha256:1c1bd67c54c5fcf6e759897852b5a584191bd6796e8d328a5ace457799801261` | 13.1.1 from `grafana -v` |
| Kafka UI | `provectuslabs/kafka-ui:latest` | `sha256:8f2ff02d64b0a7a2b71b6b3b3148b85f66d00ec20ad40c30bdcd415d46d31818` | digest pinned; no CLI version was exposed by the image entrypoint check |
| Debian builder/runtime base | `debian:bookworm-slim` | `sha256:e67eeead736ff7bbe258ef088bff683635c561b1fcfefad0806c1df4ab49ce0e` | multi-architecture OCI index, Bookworm; builder uses `ARRAKIS_BUILD_JOBS=4` by default |

The evidence was collected with `docker image inspect`, `docker run --rm ... --version` for
Prometheus and PostgreSQL, and `docker run --rm grafana/grafana:latest -v`. The host Docker engine
reported `linux/arm64`. Compose parsing passed with:

```sh
docker compose -f backend/docker-compose.yml config --quiet
```

The immutable repository references were checked with `docker buildx imagetools inspect`; all
service digests listed above resolve to multi-architecture manifest lists/indexes containing Linux
ARM64 and x64 variants. The Debian Bookworm slim base index contains Linux ARM64 and x64 as well.

The backend and frontend images were subsequently built and a synthetic ARM64 service smoke passed.
The saved [container smoke evidence](2026-12-04-container-image-smoke.md) covers model startup,
containerized ingestion/aggregation/features/news inference, persistence, and the API/UI proxy. It
does not verify x86 application runtime, a clean full-stack deployment, live provider access, or
production readiness. The Dockerfile uses Microsoft's official NuGet distribution of the native ONNX Runtime 1.31.1
package because GitHub release assets were unavailable from this environment. The exact package
was downloaded from
`https://api.nuget.org/v3-flatcontainer/microsoft.ml.onnxruntime/1.31.1/microsoft.ml.onnxruntime.1.31.1.nupkg`.
Its SHA256 was `6871ccbc97f3d5bdb4095a1dcec33aa78d56f6ed8de5980ef5fa1d9f2e7c679a`; computed SHA512
matched NuGet registration metadata:
`QvE8+JyhEccfOL7Oz1m+cSXZGYd4QK7/BtsdoCan0eaF2qqgOSVDV/H7hN5D5JJGesJ5vINCDLDVdHLnO0xjJw==`.
The package contains native headers and `libonnxruntime.so` for Linux ARM64 and x64. Its bundled
`LICENSE` is retained in the image; no .NET runtime or application dependency was added. The local
ARM64 C++ inference and container product smoke passed with this runtime.
