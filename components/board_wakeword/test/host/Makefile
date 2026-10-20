# @req AUD-2. The wake-word engine and its TensorFlow Lite Micro on the host. `make lib TFLM=.. FEATURES=.. BUILD=..` builds libtflm.a once;
# `make runner LIB=.. ENGINE=.. FEATURES=.. TFLM=.. OUT=..` links the clip runner over any copy of the engine (test_board_wakeword.py does both).
# Reference kernels, no ESP-NN: this proves the model and the wrapper, not the P4's PIE kernels.
BUILD ?= build
TFLM ?= $(error TFLM is the esp-tflite-micro tree)
FEATURES ?= $(error FEATURES is the micro-speech-features tree)
COMPONENT := ../..
ENGINE ?= $(COMPONENT)/board_wakeword.cc
M := $(TFLM)/tensorflow/lite/micro
SRC_TFLM := $(filter-out %/kernel_runner.cc %/ethosu.cc,$(wildcard $(M)/*.cc $(M)/kernels/*.cc $(M)/tflite_bridge/*.cc $(M)/arena_allocator/*.cc) \
  $(M)/memory_planner/greedy_memory_planner.cc $(M)/memory_planner/linear_memory_planner.cc \
  $(TFLM)/tensorflow/lite/kernels/kernel_util.cc $(TFLM)/tensorflow/lite/core/c/common.cc \
  $(TFLM)/tensorflow/lite/core/api/flatbuffer_conversions.cc $(TFLM)/tensorflow/lite/core/api/tensor_utils.cc \
  $(TFLM)/tensorflow/lite/kernels/internal/common.cc $(TFLM)/tensorflow/lite/kernels/internal/quantization_util.cc \
  $(TFLM)/tensorflow/lite/kernels/internal/portable_tensor_utils.cc $(TFLM)/tensorflow/lite/kernels/internal/tensor_utils.cc \
  $(TFLM)/tensorflow/lite/kernels/internal/tensor_ctypes.cc $(TFLM)/tensorflow/lite/kernels/internal/reference/portable_tensor_utils.cc \
  $(TFLM)/tensorflow/compiler/mlir/lite/core/api/error_reporter.cc $(TFLM)/tensorflow/compiler/mlir/lite/schema/schema_utils.cc)
SRC_TFLM := $(filter-out %_test.cc %/test_helper% %/testing/% %/mock_micro_graph.cc %/fake_micro_context.cc %/test_helpers.cc,$(SRC_TFLM))
SRC_FEATURES := $(wildcard $(FEATURES)/src/*.c)
INCLUDES := -I$(COMPONENT)/include -I$(FEATURES)/include -I$(TFLM) -I$(TFLM)/third_party/gemmlowp -I$(TFLM)/third_party/flatbuffers/include \
  -I$(TFLM)/third_party/ruy -I$(TFLM)/third_party/kissfft
CXXFLAGS := -O2 -std=gnu++17 -fno-rtti -fno-exceptions -DTF_LITE_STATIC_MEMORY -DTF_LITE_DISABLE_X86_NEON -w $(INCLUDES)
CFLAGS := -O2 -w -I$(FEATURES)/src $(INCLUDES)
OBJECTS := $(patsubst $(TFLM)/%.cc,$(BUILD)/tflm/%.o,$(SRC_TFLM)) $(patsubst $(FEATURES)/%.c,$(BUILD)/features/%.o,$(SRC_FEATURES))

lib: $(BUILD)/libtflm.a

runner:
	@$(CXX) $(CXXFLAGS) -o $(OUT) wakeword_clips.cc $(ENGINE) $(LIB) -lm

$(BUILD)/libtflm.a: $(OBJECTS)
	@ar rcs $@ $(OBJECTS)

$(BUILD)/tflm/%.o: $(TFLM)/%.cc
	@mkdir -p $(dir $@)
	@$(CXX) $(CXXFLAGS) -c -o $@ $<

$(BUILD)/features/%.o: $(FEATURES)/%.c
	@mkdir -p $(dir $@)
	@$(CC) $(CFLAGS) -c -o $@ $<
