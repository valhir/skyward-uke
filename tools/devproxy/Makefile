# SPDX-License-Identifier: BSD-2-Clause-Patent
CXX ?= clang++
CXXFLAGS ?= -std=c++20 -O2 -Wall -Wextra -Werror
INCLUDES := -I../../drivers/common/MuyuDevProxy
UNAME_S := $(shell uname -s)

TARGET := muyu-devproxy-helper
HOST_TEST_BIN := muyu-devproxy-helper-host-test
SRC := muyu-devproxy-helper.cpp

ifeq ($(UNAME_S),Darwin)
LDFLAGS += -framework IOKit -framework CoreFoundation
else
CXXFLAGS += -DMUYU_DEVPROXY_HELPER_HOST_TEST
endif

.PHONY: all host-test clean

all: $(TARGET)

$(TARGET): $(SRC) ../../drivers/common/MuyuDevProxy/DevProxyPolicy.h
	$(CXX) $(CXXFLAGS) $(INCLUDES) $(SRC) $(LDFLAGS) -o $@

$(HOST_TEST_BIN): $(SRC) ../../drivers/common/MuyuDevProxy/DevProxyPolicy.h
	$(CXX) -std=c++20 -O1 -g -Wall -Wextra -Werror \
	  -fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=all \
	  -DMUYU_DEVPROXY_HELPER_HOST_TEST $(INCLUDES) $(SRC) -o $@

host-test: $(HOST_TEST_BIN)
	@set -euo pipefail; \
	out="$$(printf '%s\n' \
	  '{"op":"info"}' \
	  '{"op":"ranges","kind":0}' \
	  '{"op":"mmio_read","addr":620969984,"width":4}' \
	  '{"op":"mmio_read","addr":620969996,"width":4}' \
	  '{"op":"mmio_read","addr":629194756,"width":4}' \
	  '{"op":"mmio_read","addr":629280864,"width":4}' \
	  '{"op":"mmio_read","addr":629280868,"width":4}' \
	  '{"op":"mmio_read","addr":629281072,"width":4}' \
	  '{"op":"mmio_write","addr":620969984,"width":4,"value":1}' \
	  '{"op":"mmio_write","addr":629280864,"width":4,"value":1}' \
	  '{"op":"mmio_read","addr":4286578688,"width":4}' \
	  '{"op":"mmio_read","addr":2147483648,"width":4}' \
	  '{"op":"audit_stats"}' \
	  'not-json' \
	  | ./$(HOST_TEST_BIN) --dry-run)"; \
	printf '%s\n' "$$out" | python3 -c 'import json,sys; lines=[json.loads(l) for l in sys.stdin if l.strip()]; assert len(lines)==14, len(lines); assert lines[0]["status"]==0 and lines[0]["abi_version"]==1; assert lines[1]["status"]==0 and len(lines[1]["ranges"])==2 and all(r["flags"]&1 for r in lines[1]["ranges"]); assert all(lines[i]["status"]==0 for i in range(2,8)); assert lines[8]["status"]==9 and lines[9]["status"]==9; assert lines[10]["status"]==7 and lines[11]["status"]==7; assert lines[12]["status"]==0 and lines[12]["mmio_reads"]==6 and lines[12]["denied_count"]==4; assert lines[13]["status"]==3; print("muyu-devproxy-helper host-test PASSED")'

clean:
	rm -rf $(TARGET) $(HOST_TEST_BIN) $(HOST_TEST_BIN).dSYM $(TARGET).dSYM
