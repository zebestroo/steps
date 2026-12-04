# Build, flash and monitor inside the steps-zephyr Docker image.
# Sources stay on the host and are mounted into the container at /work.

IMAGE  ?= steps-zephyr
BOARD  ?= esp32s3_devkitc/esp32s3/procpu
PORT   ?= /dev/ttyACM0
BUILD  ?= build

DOCKER = docker run --rm -i -v "$(CURDIR)":/work -w /work \
	--user $(shell id -u):$(shell id -g) -e HOME=/tmp \
	-e CCACHE_DIR=/work/$(BUILD)/.ccache -e XDG_CACHE_HOME=/work/$(BUILD)/.cache

.PHONY: image build pristine flash monitor menuconfig clean

image:
	docker build -t $(IMAGE) .

build:
	$(DOCKER) $(IMAGE) west build -b $(BOARD) -d $(BUILD) /work -- -DUSER_CACHE_DIR=/work/$(BUILD)/.cache

pristine:
	$(DOCKER) $(IMAGE) west build -p always -b $(BOARD) -d $(BUILD) /work -- -DUSER_CACHE_DIR=/work/$(BUILD)/.cache

flash:
	$(DOCKER) --device $(PORT) --group-add dialout $(IMAGE) \
		west flash -d $(BUILD) --esp-device $(PORT)

monitor:
	$(DOCKER) -t --device $(PORT) --group-add dialout $(IMAGE) \
		python3 -m serial.tools.miniterm --raw $(PORT) 115200

menuconfig:
	$(DOCKER) -t $(IMAGE) west build -d $(BUILD) -t menuconfig

clean:
	rm -rf $(BUILD)
