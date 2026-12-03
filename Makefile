CXX ?= c++
PKG_CONFIG ?= pkg-config
UNAME_S := $(shell uname -s)
EXEEXT :=

CPPFLAGS += $(shell $(PKG_CONFIG) --cflags portaudio-2.0)
CXXFLAGS ?= -O2 -g
CXXFLAGS += -std=c++17 -Wall -Wextra -Wpedantic
LDLIBS += $(shell $(PKG_CONFIG) --libs portaudio-2.0) -lpthread
ifeq ($(UNAME_S),Haiku)
LDLIBS += -lnetwork
endif
ifneq (,$(filter MINGW% MSYS%,$(UNAME_S)))
EXEEXT := .exe
LDLIBS += -lws2_32
endif

TARGET := audiomodem$(EXEEXT)

.PHONY: all clean test test-sim test-calibration

all: $(TARGET)

$(TARGET): src/audiomodem.cpp
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) $< -o $@ $(LDFLAGS) $(LDLIBS)

test: $(TARGET) test-sim
	./$(TARGET) self-test

test-sim: $(TARGET)
	./$(TARGET) simulate --scenario regression --seed 20260802 \
		--trials 2 --payload-bytes 24 --profile bootstrap

# Slow, deterministic room-link calibration. This uses no audio devices: it
# sweeps every hopping epoch through the production waveform and decoder.
test-calibration: $(TARGET)
	./$(TARGET) simulate --scenario wonderboom-to-windows --seed 20260806 \
		--trials 1 --epoch-sweep --payload-bytes 96 --profile room24 \
		--expect-correct-at-least 1.0
	./$(TARGET) simulate --scenario windows-to-yeti --seed 20260806 \
		--trials 1 --epoch-sweep --payload-bytes 32 --profile fast \
		--expect-correct-at-most 0.0
	./$(TARGET) simulate --scenario windows-to-yeti --seed 20260806 \
		--trials 1 --epoch-sweep --payload-bytes 32 --profile room24 \
		--expect-correct-at-most 0.625
	./$(TARGET) simulate --scenario windows-to-yeti --seed 20260806 \
		--trials 1 --epoch-sweep --payload-bytes 32 --profile room30 \
		--expect-correct-at-most 0.625
	./$(TARGET) simulate --scenario windows-to-yeti --seed 20260806 \
		--trials 1 --epoch-sweep --payload-bytes 40 --profile room36 \
		--expect-correct-at-least 0.75
	./$(TARGET) simulate --scenario windows-to-yeti --seed 20260804 \
		--trials 1 --epoch-sweep --payload-bytes 40 --profile room36 \
		--expect-correct-at-least 0.5 --expect-correct-at-most 0.75
	./$(TARGET) simulate --scenario windows-to-yeti --seed 20260806 \
		--trials 1 --epoch-sweep --payload-bytes 40 --profile room \
		--expect-correct-at-least 0.75
	./$(TARGET) simulate --scenario macbook-to-windows --seed 20260815 \
		--trials 1 --epoch-sweep --payload-bytes 96 --profile fast \
		--expect-correct-at-least 0.875
	./$(TARGET) simulate --scenario macbook-to-windows-20260818 \
		--seed 20260818 --trials 2 --epoch-sweep --payload-bytes 96 \
		--profile fast --expect-correct-at-least 1.0
	./$(TARGET) simulate --scenario windows-to-macbook --seed 20260815 \
		--trials 1 --epoch-sweep --payload-bytes 40 --profile room30 \
		--expect-correct-at-most 0.625
	./$(TARGET) simulate --scenario windows-to-macbook --seed 20260815 \
		--trials 1 --epoch-sweep --payload-bytes 40 --profile room36 \
		--expect-correct-at-least 0.75
	./$(TARGET) simulate --scenario windows-to-macbook --seed 20260815 \
		--trials 1 --epoch-sweep --payload-bytes 40 --profile room45 \
		--expect-correct-at-least 0.875
	./$(TARGET) simulate --scenario windows-to-macbook --seed 20260815 \
		--trials 20 --payload-bytes 40 --profile room36 \
		--expect-correct-at-least 0.85 --expect-correct-at-most 0.99

clean:
	rm -f audiomodem audiomodem.exe
