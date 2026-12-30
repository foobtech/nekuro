CC = clang
CFLAGS = -std=c11 -Wall -O1
NKC = build/nkc0

all: $(NKC) build/echo build/welcome build/cat

build:
	mkdir -p build
$(NKC): compiler/nkc0.c | build
	$(CC) $(CFLAGS) $< -o $@
build/%: bin/%.nk $(NKC)
	$(NKC) $< -o $@
test: all
	$(NKC) compiler/selftest.nk -o build/selftest
	./build/selftest && echo "selftest OK"
	./build/echo hello from nekuro
	./build/welcome
	./build/cat etc/boot
clean:
	rm -rf build
img:
	sh bootloader/mkimg.sh
