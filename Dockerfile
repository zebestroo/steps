# Build/flash environment for the stairs lighting firmware (Zephyr, ESP32-S3).
#
# The project sources are NOT copied into the image; they are mounted at
# /work by the Makefile (make image / build / flash / monitor).
#
# Every download is a separate layer, ordered from the least to the most
# likely to change, so adding a module does not re-download Zephyr or the SDK.
FROM ubuntu:22.04

ARG SDK_VERSION=0.17.2
ARG ZEPHYR_VERSION=v4.2.0

ENV DEBIAN_FRONTEND=noninteractive \
    ZEPHYR_WS=/opt/zephyrproject \
    VIRTUAL_ENV=/opt/venv \
    PATH=/opt/venv/bin:$PATH

RUN apt-get update && apt-get install -y --no-install-recommends \
        git cmake ninja-build gperf ccache dfu-util device-tree-compiler \
        wget ca-certificates xz-utils file make gcc g++ \
        python3 python3-venv python3-dev python3-pip libmagic1 \
    && rm -rf /var/lib/apt/lists/*

RUN python3 -m venv $VIRTUAL_ENV && pip install --no-cache-dir -U pip west \
    && git config --system --add safe.directory "*"

# Minimal Zephyr SDK: only the ESP32-S3 Xtensa toolchain.
RUN cd /opt \
    && wget -q https://github.com/zephyrproject-rtos/sdk-ng/releases/download/v${SDK_VERSION}/zephyr-sdk-${SDK_VERSION}_linux-x86_64_minimal.tar.xz \
    && tar xf zephyr-sdk-${SDK_VERSION}_linux-x86_64_minimal.tar.xz \
    && rm zephyr-sdk-${SDK_VERSION}_linux-x86_64_minimal.tar.xz \
    && cd zephyr-sdk-${SDK_VERSION} \
    && ./setup.sh -t xtensa-espressif_esp32s3_zephyr-elf -c

# Zephyr itself (shallow clone of the release tag).
RUN git clone --depth 1 -b $ZEPHYR_VERSION https://github.com/zephyrproject-rtos/zephyr $ZEPHYR_WS/zephyr \
    && cd $ZEPHYR_WS && west init -l zephyr

RUN cd $ZEPHYR_WS \
    && pip install --no-cache-dir -r zephyr/scripts/requirements-base.txt \
       -r zephyr/scripts/requirements-build-test.txt \
       -r zephyr/scripts/requirements-run-test.txt esptool pyserial

# Only the modules this project needs, one layer each.
RUN cd $ZEPHYR_WS && west update --narrow -o=--depth=1 hal_espressif \
    && west blobs fetch hal_espressif

# ST library used by the VL53L0X driver.
RUN cd $ZEPHYR_WS && west update --narrow -o=--depth=1 hal_st

ENV ZEPHYR_BASE=$ZEPHYR_WS/zephyr \
    ZEPHYR_TOOLCHAIN_VARIANT=zephyr

WORKDIR $ZEPHYR_WS
CMD ["/bin/bash"]
