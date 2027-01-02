# The loader is built with the PS5 payload SDK, which sets its own compiler. Run it through the
# rules in base/build.mk, which prepare the generated headers.

PS5_PAYLOAD_SDK ?= /opt/ps5-payload-sdk
PS5_HOST ?= ps5
PS5_PORT ?= 9021

ifeq ($(wildcard $(PS5_PAYLOAD_SDK)/toolchain/prospero.mk),)
    $(error set PS5_PAYLOAD_SDK to a ps5-payload-sdk checkout (looked in $(PS5_PAYLOAD_SDK)))
endif
include $(PS5_PAYLOAD_SDK)/toolchain/prospero.mk

SRC      := $(wildcard base/loader/src/*.cpp) base/core/src/text.cpp base/core/src/translation.cpp
CXXFLAGS := -DOL_PAYLOAD -std=c++20 -fno-exceptions -fno-rtti -Wall -Wextra -Wno-missing-field-initializers -Werror -O2 \
            -Ibase/loader/include -Ibase/core/include -Ibase/include -I$(GENERATED) -isystem base/third_party \
            -isystem base/third_party/bearssl/inc

# The movie decoder, when its libraries have been built (base/third_party/ffmpeg/README.md).
# Without them the payload builds as before and a movie answers Unsupported, e=1.
FFMPEG_DIR := base/third_party/ffmpeg-prebuilt/ps5
FFMPEG_LIBS := $(wildcard $(FFMPEG_DIR)/lib/libavformat.a $(FFMPEG_DIR)/lib/libavcodec.a \
                 $(FFMPEG_DIR)/lib/libswscale.a $(FFMPEG_DIR)/lib/libswresample.a \
                 $(FFMPEG_DIR)/lib/libavutil.a)
ifeq ($(words $(FFMPEG_LIBS)),5)
CXXFLAGS += -DOL_TV_FFMPEG -isystem $(FFMPEG_DIR)/include
endif

ifeq ($(ARABIC),1)
CXXFLAGS += -DOL_ARABIC
endif

# A release has neither debug information nor the folders of whoever built it.
ifeq ($(RELEASE),1)
CXXFLAGS += "-ffile-prefix-map=$(CURDIR)/="
LINKFLAGS := -Wl,--strip-debug
else
CXXFLAGS += -g
endif

ifeq ($(words $(FFMPEG_LIBS)),5)
# After the objects, as static libraries must be. No -lm/-lpthread/-ldl: the SDK has no
# libm (math resolves through libSceLibcInternal) and pthreads through libkernel.
FFMPEG_LINK := -L$(FFMPEG_DIR)/lib -lavformat -lavcodec -lswscale -lswresample -lavutil
endif

# Loads as into a game that hides its code, to try that way on a console that shows it.
ifeq ($(HIDE_CODE),1)
CXXFLAGS += -DOL_HIDE_CODE
endif

# Passes on what the core changed in the game: base/docs/TRACE.md. Only in a build made with
# TRACE=1 or 2; a normal AnubisVI build has none of it and tells the network nothing.
ifneq ($(filter 1 2,$(TRACE)),)
CXXFLAGS += -DOL_TRACE=$(TRACE)
endif

# BearSSL 0.6, vendored for the HTTPS client (base/third_party/bearssl/README.md). Plain C99,
# compiled with the payload compiler driven as C; -w as it is upstream code, not ours to warn on.
BEARSSL_SRC    := $(sort $(wildcard base/third_party/bearssl/src/*.c base/third_party/bearssl/src/*/*.c))
BEARSSL_CFLAGS := -x c -std=c99 -O2 -fPIC -w -Ibase/third_party/bearssl/inc -Ibase/third_party/bearssl/src
BEARSSL_HEADERS := $(wildcard base/third_party/bearssl/inc/*.h base/third_party/bearssl/src/*.h \
                    base/third_party/bearssl/trust_anchors.h)
# Another program that the menu brings along: base/docs/api/companion.md.
ifneq ($(COMPANION),)
CXXFLAGS += -DOL_COMPANION='"$(COMPANION)"'
endif

# One folder of objects for each output, as the flags differ.
OBJ_DIR := $(dir $(GENERATED))objects/$(notdir $(basename $(OUT)))$(if $(filter 1,$(HIDE_CODE)),-hidden)
OBJ     := $(patsubst %.cpp,$(OBJ_DIR)/%.o,$(SRC))
BEARSSL_OBJ := $(patsubst %.c,$(OBJ_DIR)/%.o,$(BEARSSL_SRC))
HEADERS := $(wildcard base/third_party/*/* base/loader/include/ol_loader/*.hpp base/core/include/core/*.hpp \
           base/include/ol/*.hpp $(GENERATED)/*.hpp)

.PHONY: all deploy

all: $(OUT)

$(OBJ_DIR)/%.o: %.cpp $(HEADERS) base/loader/Makefile
	@mkdir -p $(dir $@)
	@$(CXX) $(CXXFLAGS) -c -o $@ $<

$(OBJ_DIR)/base/third_party/bearssl/src/%.o: base/third_party/bearssl/src/%.c $(BEARSSL_HEADERS) base/loader/Makefile
	@mkdir -p $(dir $@)
	@$(CXX) $(BEARSSL_CFLAGS) -c -o $@ $<

$(OUT): $(OBJ) $(BEARSSL_OBJ) $(FFMPEG_LIBS)
# Built again also when there is none any more.
$(OBJ_DIR)/companion.txt: FORCE
	@mkdir -p $(dir $@)
	@echo '$(COMPANION)' | cmp -s - $@ || echo '$(COMPANION)' > $@

.PHONY: FORCE
FORCE:

$(OBJ_DIR)/base/loader/src/companion_file.o: $(COMPANION) $(OBJ_DIR)/companion.txt

$(OUT): $(OBJ)
	@echo '  LINK  $@'
	@$(CXX) $(CXXFLAGS) $(LINKFLAGS) -o $@ $(OBJ) $(BEARSSL_OBJ) $(FFMPEG_LINK)

deploy: $(OUT)
	$(PS5_DEPLOY) -h $(PS5_HOST) -p $(PS5_PORT) $(OUT)
