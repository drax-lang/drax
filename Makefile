CC=gcc
APP=drax

## Asm

ASM_LINKS=

FILES= ./src/dvm.c \
       ./src/dtypes.c \
       ./src/dparser.c \
       ./src/dshell.c \
       ./src/dflags.c \
       ./src/dio.c \
       ./src/dlex.c \
       ./src/dhandler.c \
       ./src/dstructs.c \
       ./src/dbuiltin.c \
       ./src/dtime.c \
	   ./src/dstring.c \
	   ./src/dgc.c \
	   ./src/deval.c \
	   ./src/doutopcode.c \
	   ./src/mods/d_mod_os.c \
	   ./src/mods/d_mod_http.c \
	   ./src/mods/d_mod_list.c \
	   ./src/mods/d_mod_native.c \
	   ./src/mods/d_mod_regex.c \
	   ./src/dperm.c \
	   ./src/mods/d_http_parser.c

DEBUGF= -ggdb \
		-g

OUTDIR=./bin/

OUTBIN= -o $(OUTDIR)$(APP)

ifeq ($(TARGET_OS),)
  ifeq ($(OS),Windows_NT)
    TARGET_OS = WIN32
  else
    UNAME_S := $(shell uname -s)
    ifeq ($(UNAME_S),Linux)
        TARGET_OS = LINUX
    else
        ifeq ($(UNAME_S),Darwin)
            TARGET_OS = OSX
        else
            TARGET_OS = BSD
        endif
    endif
  endif
endif

ifeq ($(TARGET_OS),LINUX)
	LIBS += -ldl -lrt
endif

ifdef WITH_ZLIB
	LIBS += -lz
endif

WARNING= \
		-Wextra \
		-Wundef \
		-Wshadow \
		-Wfatal-errors \
		-Wsign-compare \
		-Wwrite-strings \
		-Wredundant-decls \
		-Wdouble-promotion \
		-Wmissing-declarations \
		-Wdisabled-optimization \

FLAGS=  -std=c99 \
		-lm \
		-Wall  \
		$(WARNING) \
		$(DWN_CCFLAGS) \
		$(LIBS) \
		$(HTTP_LIB_FLAGS) \
		$(OUTBIN)

ifdef NO_SSL
  FLAGS += -DNO_SSL
endif

HAS_GOTO = $(shell $(CC) -dM -E - < /dev/null | grep -E "__GNUC__|__clang__" > /dev/null && echo 1 || echo 0)

ifeq ($(HAS_GOTO), 1)
  $(info Compiler supports goto, enabling _COMP_GOTO)
  FLAGS += -D_COMP_GOTO
endif

ifeq ($(LIGHT), 1)
    DRAX_BUILD_FULL= 
else
    DRAX_BUILD_FULL= \
	    -D_B_BUILF_FULL \
	    -ledit
endif

ifdef OPTIMIZE
  FLAGS += -fsanitize=address
endif

ifeq ($(TARGET_OS),WIN32)
	DRAX_BUILD_FULL= 
	FLAGS += -lws2_32
else
	FLAGS += -pthread
endif

DEFAULT_BUILD = \
		$(CC) \
		$(FILES) \
		./src/drax.c \
		$(ASM_LINKS) \
		$(DRAX_BUILD_FULL) \
		$(FLAGS)

all: $(HTTP_LIB_NAME)
	$(DEFAULT_BUILD)

debug: $(HTTP_LIB_NAME)
	$(DEFAULT_BUILD) $(DEBUGF)

inspect: $(HTTP_LIB_NAME)
	$(DEFAULT_BUILD) $(DEBUGF) -D_AST_INSPECT

opcode: $(HTTP_LIB_NAME)
	$(DEFAULT_BUILD) $(DEBUGF) -D_AST_INSPECT_OP

run:
	./bin/$(APP)

bug:
	$(DEFAULT_BUILD) $(DEBUGF)
	./bin/$(APP) ./bugs/bug.${id}.dx

config:
	mkdir bin

c_test:
	$(CC) -o tests/c_test_lex.o tests/c_tests/tests_lexer.c src/dlex.c
	$(CC) -o tests/c_test_parser.o tests/c_tests/tests_parser.c $(FILES) -lm $(LIBS)
	$(CC) -o tests/c_test_http.o tests/c_tests/tests_http_parser.c src/mods/d_http_parser.c
	$(CC) -o tests/c_test_list.o tests/c_tests/tests_list.c $(FILES) -lm $(LIBS)
	$(CC) -o tests/c_test_vm.o tests/c_tests/tests_vm.c $(FILES) -lm $(LIBS)
	$(CC) -o tests/c_test_regex.o tests/c_tests/tests_regex.c $(FILES) -lm $(LIBS)
	./tests/c_test_lex.o
	./tests/c_test_parser.o
	./tests/c_test_http.o
	./tests/c_test_list.o
	./tests/c_test_vm.o
	./tests/c_test_regex.o

test:
ifeq ($(TARGET_OS),WIN32)
	tests\drax\run-test.bat
else
	sh tests/drax/run-test.sh
	make c_test
endif

# runs the tests with AddressSanitizer and LeakSanitizer: any memory
# error or leak (also in the scripts that end with an error) fails.
# The second run collects all the time (4 KB threshold), so a value
# that is not reachable from the GC roots becomes a use after free.
MEMCHECK_FLAGS = -g -fsanitize=address -fno-omit-frame-pointer

memcheck:
	$(MAKE) all LIGHT=1 DWN_CCFLAGS="$(MEMCHECK_FLAGS)"
	DRAX_MEMCHECK=1 ASAN_OPTIONS=detect_leaks=1:abort_on_error=0 sh tests/drax/run-test.sh
	$(MAKE) all LIGHT=1 DWN_CCFLAGS="$(MEMCHECK_FLAGS) -DGC_INITIAL_THRESHOLD=4096"
	DRAX_MEMCHECK=1 ASAN_OPTIONS=detect_leaks=1:abort_on_error=0 sh tests/drax/run-test.sh
	$(MAKE) all

install:
	make all
	sudo cp ./bin/drax /usr/local/bin/drax
	sudo cp ./dmr/bin/dmr /usr/local/bin/dmr

clean:
	rm -rf ./bin/$(APP)
	rm -rf ./tests/c_test_lex.o
	rm -rf ./tests/c_test_parser.o
	rm -rf ./tests/c_test_http.o
	rm -rf ./tests/c_test_list.o
	rm -rf ./tests/c_test_vm.o
	rm -rf ./tests/c_test_regex.o
	rm -rf ./src/build
