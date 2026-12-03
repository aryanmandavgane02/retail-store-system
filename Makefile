# Online Retail Store Management System - build file
#
#   make            build everything into build/
#   make test       run C unit tests (no database needed)
#   sudo make install   install binaries, web files and config (see docs/INSTALL.md)

CC       ?= gcc
CFLAGS   ?= -O2 -g
CFLAGS   += -std=gnu11 -Wall -Wextra -Wformat=2 -Wshadow -Wno-format-nonliteral -D_DEFAULT_SOURCE -pthread \
            -fstack-protector-strong -D_FORTIFY_SOURCE=2
MYSQL_CFLAGS := $(shell mysql_config --cflags)
MYSQL_LIBS   := $(shell mysql_config --libs)
SSL_CFLAGS   :=
SSL_LIBS     := -lssl -lcrypto

# Homebrew (macOS development) keeps OpenSSL outside the default search path.
ifeq ($(shell uname),Darwin)
  BREW_SSL := $(shell brew --prefix openssl@3 2>/dev/null)
  ifneq ($(BREW_SSL),)
    SSL_CFLAGS += -I$(BREW_SSL)/include
    SSL_LIBS   := -L$(BREW_SSL)/lib $(SSL_LIBS)
  endif
  SSL_LIBS += -L$(shell brew --prefix)/lib
endif

ALL_CFLAGS := $(CFLAGS) $(MYSQL_CFLAGS) $(SSL_CFLAGS)
LIBS       := $(MYSQL_LIBS) $(SSL_LIBS) -pthread
# Older glibc keeps shm_open/sem_open in librt.
ifeq ($(shell uname),Linux)
  LIBS += -lrt
endif

BUILD   := build
COMMON  := src/common/buf.c src/common/config.c src/common/db.c src/common/json.c \
           src/common/logger.c src/common/security.c src/common/payment.c src/common/orders.c \
           src/common/ipc.c
CGI     := src/cgi/main.c src/cgi/cgi.c src/cgi/h_auth.c src/cgi/h_products.c \
           src/cgi/h_orders.c src/cgi/h_admin.c
HEADERS := $(wildcard src/common/*.h src/cgi/*.h src/daemon/*.h)

COMMON_OBJ := $(COMMON:src/%.c=$(BUILD)/obj/%.o)
CGI_OBJ    := $(CGI:src/%.c=$(BUILD)/obj/%.o)

.PHONY: all test install uninstall clean

all: $(BUILD)/api.cgi $(BUILD)/retailstored $(BUILD)/store-admin

$(BUILD)/obj/%.o: src/%.c $(HEADERS)
	@mkdir -p $(dir $@)
	$(CC) $(ALL_CFLAGS) -c $< -o $@

$(BUILD)/api.cgi: $(CGI_OBJ) $(COMMON_OBJ)
	$(CC) $^ -o $@ $(LIBS)

$(BUILD)/retailstored: $(BUILD)/obj/daemon/retailstored.o $(BUILD)/obj/daemon/sync.o $(COMMON_OBJ)
	$(CC) $^ -o $@ $(LIBS)

$(BUILD)/store-admin: $(BUILD)/obj/tools/store-admin.o $(COMMON_OBJ)
	$(CC) $^ -o $@ $(LIBS)

$(BUILD)/test_unit: tests/test_unit.c $(BUILD)/obj/daemon/sync.o $(COMMON_OBJ)
	$(CC) $(ALL_CFLAGS) $^ -o $@ $(LIBS)

test: $(BUILD)/test_unit
	./$(BUILD)/test_unit

# ---- installation (Linux) ----
PREFIX  ?= /opt/retailstore
WWWDIR  ?= /var/www/retailstore
CONFDIR ?= /etc/retailstore
WEBUSER ?= www-data

install: all
	install -d $(PREFIX)/bin $(PREFIX)/cgi-bin $(WWWDIR) $(CONFDIR)
	install -m 0755 $(BUILD)/api.cgi $(PREFIX)/cgi-bin/api.cgi
	install -m 0755 $(BUILD)/retailstored $(BUILD)/store-admin $(PREFIX)/bin/
	install -m 0644 www/*.html www/*.css www/*.js www/*.svg $(WWWDIR)/
	install -d -o $(WEBUSER) -g $(WEBUSER) -m 0750 /var/log/retailstore /var/lib/retailstore \
	        /var/lib/retailstore/reports
	@if [ ! -f $(CONFDIR)/retailstore.conf ]; then \
	    install -m 0640 -g $(WEBUSER) conf/retailstore.conf.example $(CONFDIR)/retailstore.conf; \
	    echo ">> Edit $(CONFDIR)/retailstore.conf and set DB_PASS"; fi
	install -m 0644 conf/apache-retailstore.conf /etc/apache2/sites-available/retailstore.conf
	install -m 0644 conf/retailstored.service /etc/systemd/system/retailstored.service

uninstall:
	rm -rf $(PREFIX) $(WWWDIR)
	rm -f /etc/apache2/sites-available/retailstore.conf /etc/systemd/system/retailstored.service

clean:
	rm -rf $(BUILD)
