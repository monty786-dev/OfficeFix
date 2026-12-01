# Office 2010 Winlator Helper
#   make test   - native unit tests for the log analyzer (any Linux/macOS with gcc)
#   make all    - cross-compile OfficeHelper-x64.exe and OfficeHelper-x86.exe
#                 (needs: gcc-mingw-w64-x86-64 gcc-mingw-w64-i686)

CC      ?= gcc
CC64    ?= x86_64-w64-mingw32-gcc
CC32    ?= i686-w64-mingw32-gcc
CFLAGS  ?= -O2 -Wall -Wextra
WINLIBS  = -lcomdlg32 -ladvapi32 -luser32 -lgdi32 -lkernel32
WINFLAGS = -mwindows -static -s
SRC      = src/main.c src/log_analyzer.c

.PHONY: all test clean

all: dist/OfficeHelper-x64.exe dist/OfficeHelper-x86.exe

dist/OfficeHelper-x64.exe: $(SRC) src/log_analyzer.h
	mkdir -p dist
	$(CC64) $(CFLAGS) $(WINFLAGS) -Isrc -o $@ $(SRC) $(WINLIBS)

dist/OfficeHelper-x86.exe: $(SRC) src/log_analyzer.h
	mkdir -p dist
	$(CC32) $(CFLAGS) $(WINFLAGS) -Isrc -o $@ $(SRC) $(WINLIBS)

test: build/test_analyzer
	./build/test_analyzer tests/sample_setup_failure.log

build/test_analyzer: tests/test_analyzer.c src/log_analyzer.c src/log_analyzer.h
	mkdir -p build
	$(CC) $(CFLAGS) -Isrc -o $@ tests/test_analyzer.c src/log_analyzer.c

clean:
	rm -rf build dist
