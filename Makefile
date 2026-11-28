IMAGE ?= stm32c0-wokwi-build:local
DP_BUILD_ID ?= dp5-product
DP_QP ?= 1
DP_PORT_PROBE ?= 0
DP_RTOS ?= 1
DP_TICK_HZ ?= 1000
DP_HEAP_SIZE ?= 256
DP_STACK_CHECK ?= 2
DP_DIAG ?= 0
BUILD_DIR ?= build-product

.PHONY: image build clean

image:
	docker build -t $(IMAGE) docker

build: image demo-media
	docker run --rm -v "$(CURDIR):/workspace" -w /workspace \
		--user "$(shell id -u):$(shell id -g)" $(IMAGE) \
		make -C firmware all DP_BUILD_ID="$(DP_BUILD_ID)" DP_RTOS=$(DP_RTOS) DP_QP=$(DP_QP) DP_PORT_PROBE=$(DP_PORT_PROBE) DP_DIAG=$(DP_DIAG) DP_TICK_HZ=$(DP_TICK_HZ) DP_HEAP_SIZE=$(DP_HEAP_SIZE) DP_STACK_CHECK=$(DP_STACK_CHECK) BUILD_DIR=$(BUILD_DIR)

clean:
	$(MAKE) -C firmware clean BUILD_DIR=$(BUILD_DIR)

.PHONY: flash monitor
flash:
	@echo "VS Code: Wokwi: Start Simulator (uses wokwi.toml ELF/HEX)"

monitor:
	python3 tools/monitor.py

.PHONY: demo-media test
HOST_CC ?= cc
demo-media:
	python3 tools/init_demo_media.py

test:
	python3 tools/check_dependencies.py
	python3 tools/check_diagram.py
	mkdir -p build-host
	$(HOST_CC) -std=c11 -Wall -Wextra -Werror -Ifirmware/Devices -Ifirmware/App tests/test_sensors.c firmware/Devices/dp_sensors.c firmware/App/dp_quality.c -o build-host/test-sensors
	./build-host/test-sensors
	$(HOST_CC) -std=c11 -Wall -Wextra -Werror -Ifirmware/Devices tests/test_sd.c firmware/Devices/dp_sd.c firmware/Devices/dp_card_step.c -o build-host/test-sd
	./build-host/test-sd
	$(HOST_CC) -std=c11 -Wall -Wextra -Werror -Ifirmware/App tests/test_portion.c firmware/App/dp_portion.c firmware/App/dp_journal.c -o build-host/test-portion
	./build-host/test-portion
	$(HOST_CC) -std=c11 -Wall -Wextra -Werror -Ifirmware/App tests/test_powercut.c firmware/App/dp_journal.c -o build-host/test-powercut
	./build-host/test-powercut

.PHONY: coverage
coverage:
	python3 tools/coverage.py
