# syntax=docker/dockerfile:1
# Hermetic multi-stage build. Base image pinned by immutable digest; toolchain packages
# pinned to exact Debian 12 (bookworm) versions. No network access is needed after the
# toolchain layer: CMake uses no FetchContent/ExternalProject and the test harness is local.

ARG BASE_IMAGE=debian:12.12-slim@sha256:d5d3f9c23164ea16f31852f95bd5959aad1c5e854332fe00f7b3a20fcc9f635c

# ---- Stage 1: pinned toolchain ------------------------------------------------------------
FROM ${BASE_IMAGE} AS toolchain
ENV DEBIAN_FRONTEND=noninteractive
RUN apt-get update \
 && apt-get install -y --no-install-recommends \
      g++=4:12.2.0-3 \
      cmake=3.25.1-1 \
      make=4.3-4.1 \
 && rm -rf /var/lib/apt/lists/*

# ---- Stage 2: build + full test gate (image build fails if any invariant fails) -----------
FROM toolchain AS verify
WORKDIR /src
COPY CMakeLists.txt Makefile ./
COPY src ./src
COPY tests ./tests
COPY data ./data
RUN make test

# ---- Stage 3: runtime — `docker run` re-runs the complete one-command pipeline ------------
FROM toolchain AS runtime
WORKDIR /app
COPY --from=verify /src /app
RUN rm -rf /app/build
CMD ["make", "run"]
