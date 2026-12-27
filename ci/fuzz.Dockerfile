# The image the fuzz pipeline builds and fuzzes in.
FROM debian:trixie

RUN apt-get update \
    && apt-get install -y --no-install-recommends clang libclang-rt-dev \
      cmake make libedit-dev libtommath-dev libunistring-dev \
    && rm -rf /var/lib/apt/lists/*

# A fresh volume mounted here takes over the mode, so any user can write.
RUN mkdir -m 1777 /corpus
