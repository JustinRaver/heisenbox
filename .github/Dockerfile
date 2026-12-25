FROM debian:trixie-slim
RUN apt-get update && apt-get install -y --no-install-recommends clang-19 libclang-rt-19-dev make python3 libc6-dev \
  && rm -rf /var/lib/apt/lists/*
ENV CC=clang-19
