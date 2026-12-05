# Makefile - Proxy SOCKSv5 (TP Final, Protocolos de Comunicación, ITBA)
#
# Targets:
#   make          -> bin/socks5d y bin/client
#   make test     -> compila y corre tests de libcheck (test/*_test.c)
#   make debug    -> -O0 -g -fsanitize=address,undefined
#                    (requiere `make clean` previo: los .o de `make` no llevan ASan).
#                    Deja la marca bin/.debug: `make test` y `make` posteriores
#                    siguen con sanitizers hasta `make clean`.
#   make clean

CC      ?= cc
CFLAGS  ?= -O2
CFLAGS  += -std=c11 -pedantic -Wall -Wextra -D_POSIX_C_SOURCE=200809L -MMD -MP
LDFLAGS ?=
LDLIBS  ?= -lpthread

SRC_DIR    := src
CLIENT_DIR := client
TEST_DIR   := test
BIN_DIR    := bin
OBJ_DIR    := $(BIN_DIR)/obj
TEST_BIN   := $(BIN_DIR)/test

# --- modo debug -------------------------------------------------------------
# Activo si se pidió `debug` o si un `make debug` anterior dejó la marca: así
# `make debug && make test` no linkea tests sin ASan contra objetos con ASan.
SANITIZE    := -fsanitize=address,undefined
DEBUG_STAMP := $(BIN_DIR)/.debug
ifneq ($(filter debug,$(MAKECMDGOALS))$(wildcard $(DEBUG_STAMP)),)
CFLAGS  := -O0 -g $(SANITIZE) $(filter-out -O2,$(CFLAGS))
LDFLAGS += $(SANITIZE)
endif

# La marca se evalúa al arrancar make, así que estas combinaciones dejarían
# objetos con y sin sanitizers mezclados: se rechazan.
#  - `make clean all` (o `clean test`, ...): compila con el modo viejo y
#    después de borrar la marca.
#  - `make debug` sobre objetos de un `make` normal (sin marca).
ifneq ($(filter clean,$(MAKECMDGOALS)),)
ifneq ($(filter-out clean,$(MAKECMDGOALS)),)
$(error `make clean' va solo: corré `make clean' y después `make $(filter-out clean,$(MAKECMDGOALS))')
endif
endif
ifneq ($(filter debug,$(MAKECMDGOALS)),)
ifeq ($(wildcard $(DEBUG_STAMP)),)
ifneq ($(wildcard $(OBJ_DIR)/*.o),)
$(error hay objetos sin sanitizers en $(OBJ_DIR): corré `make clean' antes de `make debug')
endif
endif
endif

SERVER := $(BIN_DIR)/socks5d
CLIENT := $(BIN_DIR)/client

# --- servidor ---------------------------------------------------------------
SRV_SRCS := $(wildcard $(SRC_DIR)/*.c)
SRV_OBJS := $(patsubst $(SRC_DIR)/%.c,$(OBJ_DIR)/%.o,$(SRV_SRCS))
# objetos linkeables por tests y cliente (todo menos main.o)
LIB_OBJS := $(filter-out $(OBJ_DIR)/main.o,$(SRV_OBJS))

# --- cliente ----------------------------------------------------------------
CLI_SRCS := $(wildcard $(CLIENT_DIR)/*.c)
CLI_OBJS := $(patsubst $(CLIENT_DIR)/%.c,$(OBJ_DIR)/client_%.o,$(CLI_SRCS))
# módulos de src/ que el cliente puede reusar (I/O bloqueante permitida solo acá)
CLI_SHARED := $(OBJ_DIR)/netutils.o $(OBJ_DIR)/buffer.o

# --- tests ------------------------------------------------------------------
TEST_SRCS := $(wildcard $(TEST_DIR)/*_test.c)
TEST_BINS := $(patsubst $(TEST_DIR)/%.c,$(TEST_BIN)/%,$(TEST_SRCS))
# tests que incluyen el .c directamente (#include "buffer.c") -> no linkear el .o
TESTS_SELF_CONTAINED := buffer_test selector_test
CHECK_CFLAGS := $(shell pkg-config --cflags check 2>/dev/null)
CHECK_LIBS   := $(shell pkg-config --libs check 2>/dev/null || echo -lcheck)

# archivos de dependencias generados por -MMD (cambios en headers recompilan)
DEPS := $(SRV_OBJS:.o=.d) $(CLI_OBJS:.o=.d) $(addsuffix .d,$(TEST_BINS))

.PHONY: all clean test debug dirs

all: dirs $(SERVER) $(CLIENT)

dirs:
	@mkdir -p $(OBJ_DIR) $(TEST_BIN)

$(SERVER): $(SRV_OBJS)
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ $^ $(LDLIBS)

$(CLIENT): $(CLI_OBJS) $(CLI_SHARED)
	@if [ -z "$(CLI_OBJS)" ]; then echo "client/: sin fuentes todavía, se omite $(CLIENT)"; else \
	    $(CC) $(CFLAGS) $(LDFLAGS) -o $@ $^ $(LDLIBS); fi

$(OBJ_DIR)/%.o: $(SRC_DIR)/%.c | dirs
	$(CC) $(CFLAGS) -I$(SRC_DIR) -c -o $@ $<

$(OBJ_DIR)/client_%.o: $(CLIENT_DIR)/%.c | dirs
	$(CC) $(CFLAGS) -I$(SRC_DIR) -I$(CLIENT_DIR) -c -o $@ $<

$(TEST_BIN)/%: $(TEST_DIR)/%.c $(LIB_OBJS) | dirs
	$(CC) $(CFLAGS) $(CHECK_CFLAGS) -I$(SRC_DIR) -I$(TEST_DIR) -o $@ $< \
	    $(if $(filter $*,$(TESTS_SELF_CONTAINED)),,$(LIB_OBJS)) $(LDFLAGS) $(CHECK_LIBS) $(LDLIBS)

test: $(TEST_BINS)
	@rc=0; for t in $(TEST_BINS); do echo "== $$t"; $$t || rc=1; done; exit $$rc

# La marca se escribe ANTES de compilar cualquier objeto (prerrequisito
# order-only): si la compilación se corta a mitad, los objetos con ASan que
# hayan quedado siguen marcados como debug. Sin make recursivo, así
# `make -j debug test` no compila el mismo .o desde dos procesos.
ifneq ($(filter debug,$(MAKECMDGOALS)),)
$(SRV_OBJS) $(CLI_OBJS) $(TEST_BINS): | $(DEBUG_STAMP)
endif

$(DEBUG_STAMP):
	@mkdir -p $(BIN_DIR) && touch $@

debug: all

clean:
	rm -rf $(BIN_DIR)

-include $(DEPS)
