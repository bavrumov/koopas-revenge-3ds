# The Mac host build: the same runtime and port code, a software renderer, PNG
# frames and scripted input. make -C host  ->  build/host/koopa (run from the repo root)
CC ?= clang
ROOT := ..
OUT := $(ROOT)/build/host
CFLAGS := -O2 -g -Wall -Wextra -Wno-unused-parameter -Wno-sign-compare -Wno-missing-field-initializers -std=gnu11 -DKOOPA_HOST
ifdef SAN
CFLAGS += -fsanitize=address,undefined -fno-omit-frame-pointer
LDFLAGS += -fsanitize=address,undefined
endif
SRC := host.c $(wildcard $(ROOT)/source/runtime/*.c) $(wildcard $(ROOT)/source/game/*.c) $(wildcard $(ROOT)/source/gen/*.c)
OBJ := $(patsubst %.c,$(OUT)/%.o,$(notdir $(SRC)))
VPATH := . $(ROOT)/source/runtime $(ROOT)/source/game $(ROOT)/source/gen

$(OUT)/koopa: $(OBJ)
	$(CC) $(LDFLAGS) -o $@ $^ -lm

$(OUT)/%.o: %.c | $(OUT)
	$(CC) $(CFLAGS) -MMD -c -o $@ $<

$(OUT):
	mkdir -p $@

clean:
	rm -rf $(OUT)

-include $(OBJ:.o=.d)
