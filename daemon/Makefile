VERSAO ?= 1.1.0
PREFIX ?= /usr
LIBDIR ?= $(PREFIX)/lib
CFLAGS ?= -O2 -Wall -Wextra
BPF_OBJ = $(LIBDIR)/hidaccel/hidaccel.bpf.o
# LIBBPF_LIBS pode apontar para uma libbpf.a estática (usado no CI)
LIBBPF_CFLAGS ?=
LIBBPF_LIBS ?= -lbpf
BPF_INC ?=

all: hidaccel hidaccel.bpf.o

hidaccel.bpf.o: hidaccel.bpf.c hidaccel.h
	clang -O2 -g -target bpf -mcpu=v3 -D__TARGET_ARCH_x86 $(BPF_INC) -c $< -o $@

hidaccel: hidaccel.c hidaccel.h
	$(CC) $(CFLAGS) $(LIBBPF_CFLAGS) -DHA_VERSAO='"$(VERSAO)"' -DHA_BPF_OBJ='"$(BPF_OBJ)"' $< -o $@ $(LIBBPF_LIBS) -lm

install: all
	install -Dm755 hidaccel $(DESTDIR)$(PREFIX)/bin/hidaccel
	install -Dm644 hidaccel.bpf.o $(DESTDIR)$(BPF_OBJ)

clean:
	rm -f hidaccel hidaccel.bpf.o
.PHONY: all install clean
