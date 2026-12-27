# the build machine for CI; run it locally to reproduce a CI failure
FROM ubuntu:24.04

RUN apt-get update \
    && apt-get install -y --no-install-recommends g++-14 cmake ninja-build \
    && rm -rf /var/lib/apt/lists/*

ENV CC=gcc-14 CXX=g++-14
WORKDIR /src
