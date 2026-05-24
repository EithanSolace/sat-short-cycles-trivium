FROM ubuntu:24.04

ENV DEBIAN_FRONTEND=noninteractive

RUN apt-get update && apt-get install -y --no-install-recommends \
    build-essential \
    g++ \
    git \
    time \
    python3 \
    python3-pip \
    cmake \
    minisat \
    cryptominisat \
    && rm -rf /var/lib/apt/lists/*

WORKDIR /workspace

COPY . /workspace

RUN cmake -S . -B build_release -DCMAKE_BUILD_TYPE=Release \
    && cmake --build build_release -j"$(nproc)"

