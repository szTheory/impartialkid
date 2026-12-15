# SPDX-License-Identifier: Apache-2.0
FROM debian:bookworm AS reference
RUN apt-get update && apt-get install -y --no-install-recommends \
        build-essential ca-certificates git && rm -rf /var/lib/apt/lists/*
WORKDIR /freechaf
RUN git init && \
    git fetch --depth=1 https://github.com/libretro/FreeChaF.git 76c7a84f1f7e80f3e6f2bba96fe100cb24e99124 && \
    git checkout --detach FETCH_HEAD && git submodule update --init --depth=1 && \
    make -j2

FROM debian:bookworm
RUN apt-get update && apt-get install -y --no-install-recommends \
        retroarch=1.14.0+dfsg-1 python3-pil xauth xdotool xvfb && \
    rm -rf /var/lib/apt/lists/*
COPY --from=reference /freechaf/freechaf_libretro.so /usr/local/lib/freechaf_libretro.so
