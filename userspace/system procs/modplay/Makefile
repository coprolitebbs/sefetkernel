# Makefile для сборки modplay на POSIX-системах и Windows.
#
#   make            — текущая система: Linux/BSD (OSS /dev/dsp, при
#                     отказе WAV-файл) или macOS (CoreAudio, при отказе
#                     WAV-файл)
#   make windows    — Windows (mingw64): кросс-компилятор
#                     x86_64-w64-mingw32-gcc или родной gcc под MSYS2
#   make fast       — то же, что make, но с -O0 -g (отладка)
#   make run ARGS=... — собрать и запустить
#   make clean
#
# Пример: ./modplay track2.mod -wav /tmp/out.wav -fast
#
# Sefet OS собирается не здесь, а build.sh из корня репозитория
# (ядро modplay.c + sefet/mp_sefet.c + sefet/main_sefet.c с -DSEFET_OS).

CC      ?= cc
CFLAGS  ?= -O2 -Wall -Wextra -std=gnu99
LDFLAGS ?=

TARGET = modplay
SRC    = modplay.c posix/mp_posix.c posix/main_posix.c
HDR    = include/mp_platform.h

ifeq ($(OS),Windows_NT)
    # родная сборка в Windows (MSYS2/MinGW): waveOut-вывод,
    # conio-клавиатура (winmm добавляется ниже по SRC)
    SRC = modplay.c posix/mp_win.c posix/main_posix.c
    TARGET = modplay.exe
else
    UNAME := $(shell uname -s)
    ifeq ($(UNAME),Darwin)
	# macOS: OSS нет — вывод через CoreAudio (AudioUnit default
	# output), при отказе — WAV-файл. Нужны системные фреймворки.
	CFLAGS  += -DMP_NO_OSS
	LDFLAGS += -framework AudioUnit -framework CoreAudio \
	           -framework CoreFoundation
    endif
endif

ifneq ($(findstring mp_win,$(SRC)),)
    LDFLAGS += -lwinmm
endif

all: $(TARGET)

$(TARGET): $(SRC) $(HDR)
	$(CC) $(CFLAGS) -o $@ $(SRC) $(LDFLAGS)

fast: CFLAGS := -O0 -g -Wall -Wextra -std=gnu99
fast: clean $(TARGET)

windows:
	$(MAKE) CC=x86_64-w64-mingw32-gcc TARGET=modplay.exe \
	    SRC="modplay.c posix/mp_win.c posix/main_posix.c" all

windows32:
	$(MAKE) CC=i686-w64-mingw32-gcc TARGET=modplay.exe \
	    SRC="modplay.c posix/mp_win.c posix/main_posix.c" all

run: $(TARGET)
	./$(TARGET) $(ARGS)

clean:
	rm -f modplay modplay.exe

.PHONY: all fast windows windows32 run clean
