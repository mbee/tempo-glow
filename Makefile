# Containerized ESP-IDF v5.5 workflow (zero host toolchain required)
CONTAINER_ENGINE ?= podman
IDF_IMAGE        ?= docker.io/espressif/idf:release-v5.5
TARGET           ?= esp32c6
PORT             ?= /dev/ttyACM0
BAUD             ?= 460800
OTA_HOST         ?= tempo-glow.local
OTA_TOKEN        ?=

# Use :Z on SELinux hosts (Fedora/RHEL). In rootless podman, container UID 0 maps
# cleanly to the host user while still permitting /opt/esp component-manager cache writes.
IDF_RUN := $(CONTAINER_ENGINE) run --rm \
	-v "$(CURDIR):/project:Z" \
	-w /project \
	$(IDF_IMAGE)

IDF_RUN_TTY := $(CONTAINER_ENGINE) run --rm -it \
	-v "$(CURDIR):/project:Z" \
	-w /project \
	$(IDF_IMAGE)

IDF_RUN_DEV := $(CONTAINER_ENGINE) run --rm -it \
	--security-opt label=disable \
	--device="$(PORT):$(PORT)" \
	--group-add=keep-groups \
	-v "$(CURDIR):/project:Z" \
	-w /project \
	$(IDF_IMAGE)

.PHONY: help pull set-target menuconfig build flash monitor flash-monitor ota clean fullclean test shell

help:
	@echo "tempo-glow — ESP32-C6 EDF Tempo LED Matrix (ESP-IDF v5.5 via $(CONTAINER_ENGINE))"
	@echo ""
	@echo "Targets:"
	@echo "  make pull           Pull the ESP-IDF container image ($(IDF_IMAGE))"
	@echo "  make menuconfig     Configure Wi-Fi, MQTT, OTA, GPIO pins, brightness, PIR"
	@echo "  make build          Compile the ESP32-C6 firmware"
	@echo "  make flash          Flash firmware over USB ($(PORT))"
	@echo "  make monitor        Open serial monitor on $(PORT)"
	@echo "  make flash-monitor  Build, flash over USB, and open serial monitor on $(PORT)"
	@echo "  make ota            Build & push firmware over Wi-Fi (OTA_HOST=$(OTA_HOST) OTA_TOKEN=...)"
	@echo "  make test           Run host-side C unit tests (gcc)"
	@echo "  make clean          Clean build artifacts"
	@echo "  make fullclean      Remove build/, managed_components/, and dependencies.lock"
	@echo "  make shell          Open an interactive shell inside the ESP-IDF container"

pull:
	$(CONTAINER_ENGINE) pull $(IDF_IMAGE)

set-target:
	$(IDF_RUN) idf.py set-target $(TARGET)

menuconfig:
	$(IDF_RUN_TTY) idf.py menuconfig

build:
	$(IDF_RUN) idf.py build

flash:
	$(IDF_RUN_DEV) idf.py -p $(PORT) -b $(BAUD) flash

monitor:
	$(IDF_RUN_DEV) idf.py -p $(PORT) monitor

flash-monitor: flash
	@sleep 1
	@$(MAKE) monitor PORT=$(PORT)

ota: build
	@echo "Pushing build/tempo-glow.bin to http://$(OTA_HOST)/ota ..."
	@curl -fS --progress-bar -X POST \
		$(if $(OTA_TOKEN),-H "X-OTA-Token: $(OTA_TOKEN)",) \
		--data-binary @build/tempo-glow.bin \
		"http://$(OTA_HOST)/ota"

clean:
	$(IDF_RUN) idf.py clean

fullclean:
	rm -rf build managed_components dependencies.lock

test:
	gcc -Wall -Wextra -Werror -std=c11 -I main \
		test_host/test_logic.c main/tempo_logic.c main/display_logic.c \
		main/ota_logic.c main/font5x7.c \
		-lm -o test_host/test_logic
	./test_host/test_logic

shell:
	$(IDF_RUN_TTY) bash
