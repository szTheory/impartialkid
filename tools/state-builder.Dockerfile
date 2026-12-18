# SPDX-License-Identifier: Apache-2.0
# Disposable Linux core builder for the isolated state session. It is built and
# run as linux/amd64 because the session container is linux/amd64: an arm64
# builder would emit a shared object the emulated session could not load.
FROM debian:bookworm
RUN apt-get update && apt-get install -y --no-install-recommends \
        build-essential cmake && \
    rm -rf /var/lib/apt/lists/*
WORKDIR /src
