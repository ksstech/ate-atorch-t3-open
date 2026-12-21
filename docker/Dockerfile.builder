# syntax=docker/dockerfile:1
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (c) 2026 - André M Maree / KSS Technologies (Pty) Ltd.
# Pinned AC707N (BR35) builder image for ATORCH T3 Open Firmware.
# Base package layout follows ThomasSebastianLE/Open-Atorch-T3@b60c326;
# JieLi toolchain and post-build archive URLs are pinned by SHA-256.
FROM --platform=linux/amd64 ubuntu:22.04@sha256:f8094bc50f643efc04935a4bc01e4050c7e117cfaefc6653c8215aa876f7762f

ARG JIELI_TOOLCHAIN_URL="https://jl-update.oss-cn-shenzhen.aliyuncs.com/jieli-linux-toolchains-20260730.1.tar.xz"
ARG JIELI_TOOLCHAIN_SHA256="a1545cddbc451a06bac43eb5cd96d831470c42a97c5c0b1f98879a20fc7647bd"
ARG JIELI_POSTBUILD_URL="https://jl-update.oss-cn-shenzhen.aliyuncs.com/jieli-linux-post-build-tools-20261215.1.tar.xz"
ARG JIELI_POSTBUILD_SHA256="eef685b78c3513b5241144bd42345002d6d5014a894c8c639584192896c66b5b"

ENV DEBIAN_FRONTEND=noninteractive

RUN dpkg --add-architecture i386 \
    && apt-get update \
    && apt-get install -y --no-install-recommends \
        build-essential \
        make \
        git \
        curl \
        ca-certificates \
        xz-utils \
        tar \
        python3 \
        python3-pip \
        file \
        findutils \
        coreutils \
        gawk \
        sed \
        libc6:i386 \
        libstdc++6:i386 \
        libgcc-s1:i386 \
        zlib1g:i386 \
    && rm -rf /var/lib/apt/lists/*

# JieLi Linux pi32v2 LLVM/Clang Toolchain -> /opt/jieli (SHA-256 verified)
RUN curl -fL --retry 3 --retry-delay 5 "${JIELI_TOOLCHAIN_URL}" -o /tmp/jieli-toolchain.tar.xz \
    && echo "${JIELI_TOOLCHAIN_SHA256}  /tmp/jieli-toolchain.tar.xz" | sha256sum -c - \
    && mkdir -p /opt/jieli \
    && tar -xJf /tmp/jieli-toolchain.tar.xz -C /opt/jieli --strip-components=1 \
    && rm -f /tmp/jieli-toolchain.tar.xz \
    && test -x /opt/jieli/pi32v2/bin/clang \
    && /opt/jieli/pi32v2/bin/clang --version

# JieLi Linux Post-Build-Tools -> /opt/jieli/postbuild (SHA-256 verified)
RUN curl -fL --retry 3 --retry-delay 5 "${JIELI_POSTBUILD_URL}" -o /tmp/jieli-postbuild.tar.xz \
    && echo "${JIELI_POSTBUILD_SHA256}  /tmp/jieli-postbuild.tar.xz" | sha256sum -c - \
    && mkdir -p /tmp/pb /opt/jieli/postbuild \
    && tar -xJf /tmp/jieli-postbuild.tar.xz -C /tmp/pb \
    && src="$(dirname "$(find /tmp/pb -name isd_download -type f -print -quit)")" \
    && test -n "$src" \
    && cp -a "$src"/. /opt/jieli/postbuild/ \
    && chmod +x /opt/jieli/postbuild/* \
    && rm -rf /tmp/pb /tmp/jieli-postbuild.tar.xz \
    && for t in isd_download ufw_maker fw_add packres json_to_res fat_comm remove_tailing_zeros; do \
         test -x "/opt/jieli/postbuild/$t"; \
       done

ENV PATH="/opt/jieli/pi32v2/bin:/opt/jieli/postbuild:${PATH}"

WORKDIR /workspace
