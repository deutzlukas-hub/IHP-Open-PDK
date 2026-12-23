include ../../gnucap.mk

MODELGEN_VERILOG = gnucap-mg-vams
OPENVAF = openvaf-r
IHP_VERILOG_DIR = ../../../verilog-a

MGFLAGS = -I $(shell gnucap-conf --includedir) -I . -I ..
OPENVAF_FLAGS ?= -A macro_overwritten

TARGET_DIR = ../../plugins/paramset
OSDI_DIR = $(TARGET_DIR)
OSDI_BUNDLE = ../../plugins/sg13g2.osdi

TARGETS = \
	resistor \
	capacitor \
	diode \
	sg13g2_moscap \
	sg13g2_svaricaphv \
	sg13g2_moslv \
	sg13g2_moslv_rf \
	sg13g2_moshv \
	sg13g2_moshv_rf \
	sg13g2_hbt

PLUGINS = $(TARGETS:%=$(TARGET_DIR)/%_paramset.so)
OBJECTS = $(TARGETS:%=$(TARGET_DIR)/%_paramset.o)
SOURCES = $(TARGETS:%=%.va)

# Compact models required by each family.
MODELS_resistor = r3_cmc
MODELS_capacitor = cap_cmomi cap_cmomf
MODELS_sg13g2_moscap = psp103
MODELS_sg13g2_svaricaphv = mosvar
MODELS_sg13g2_moslv = psp103
MODELS_sg13g2_moslv_rf = psp103
MODELS_sg13g2_moshv = psp103
MODELS_sg13g2_moshv_rf = psp103
MODELS_sg13g2_hbt = vbic_1p3
BUNDLE_MODELS = $(sort $(foreach target,$(TARGETS),$(MODELS_$(target))))

# Default target
# Keep objects for the top-level bundle.
all: $(PLUGINS) $(OBJECTS)

# Create target directories if they don't exist
$(sort $(TARGET_DIR) $(OSDI_DIR)):
	mkdir -p "$@"

# Auto-generate convenience targets for each item in TARGETS
$(TARGETS): %: $(TARGET_DIR)/%_paramset.so
# Auto-generate convenience targets to dump each item in TARGETS
$(TARGETS:%=dump-%): dump-%: %_paramset.dump.va
# Build the native OpenVAF paramsets, individually or as a library.
osdi: $(TARGETS:%=osdi-%)
$(TARGETS:%=osdi-%): osdi-%: $(OSDI_DIR)/%_paramset.osdi
osdi-bundle: $(OSDI_BUNDLE)

# Apply family-specific include paths to both code generation and VA dumps.
define PARAMSET_FLAGS
$(TARGET_DIR)/$(1)_paramset.cc $(1)_paramset.dump.va: \
	MGFLAGS += $(addprefix -I $(IHP_VERILOG_DIR)/,$(MODELS_$(1)))
$(OSDI_DIR)/$(1)_paramset.osdi: \
	OSDI_INCLUDES += $(addprefix -I $(IHP_VERILOG_DIR)/,$(MODELS_$(1)))
endef
$(foreach target,$(TARGETS),$(eval $(call PARAMSET_FLAGS,$(target))))

# Declare the entry source first so $< remains the build entry source when the
# included-source prerequisites below are added to these targets.
$(TARGETS:%=$(TARGET_DIR)/%_paramset.cc): $(TARGET_DIR)/%_paramset.cc: %.va | $(TARGET_DIR)
	$(MODELGEN_VERILOG) $(MGFLAGS) -o $@ --cc $<

$(TARGETS:%=%_paramset.dump.va): %_paramset.dump.va: %.va
	$(MODELGEN_VERILOG) $(MGFLAGS) -o $@ --dump $<

$(TARGETS:%=$(OSDI_DIR)/%_paramset.osdi): $(OSDI_DIR)/%_paramset.osdi: %.va Makefile Makefile.deps | $(OSDI_DIR)
	$(OPENVAF) $(OPENVAF_FLAGS) $(OSDI_INCLUDES) "$<" -o "$@"

$(OSDI_BUNDLE): sg13g2_osdi.va Makefile Makefile.deps
	@mkdir -p "$(@D)"
	$(OPENVAF) $(OPENVAF_FLAGS) \
	  $(addprefix -I $(IHP_VERILOG_DIR)/,$(BUNDLE_MODELS)) "$<" -o "$@"

include Makefile.deps

# Naming the generated C++ as explicit targets above would make it permanent:
# GNU make only treats a file as intermediate, and deletes it after the build,
# when it is never mentioned as a target or prerequisite. These are hundreds of
# MB, so keep them intermediate; the dependencies above still decide when the
# chain has to be rebuilt.
.INTERMEDIATE: $(TARGETS:%=$(TARGET_DIR)/%_paramset.cc)

# Compile generated C++ to object
$(TARGET_DIR)/%.o: $(TARGET_DIR)/%.cc
	${CXX} $(GNUCAP_CPPFLAGS) $(CPPFLAGS) -c -fPIC ${GNUCAP_CXXFLAGS} ${CXXFLAGS} $< -o $@

# Link object to shared library
$(TARGET_DIR)/%.so: $(TARGET_DIR)/%.o
	${CXX} -shared ${GNUCAP_LDFLAGS} ${LDFLAGS} $< -o $@

# Clean plugins
clean:
	rm -f $(PLUGINS)
	rm -f $(TARGETS:%=$(TARGET_DIR)/%_paramset.cc)
	rm -f $(TARGETS:%=$(TARGET_DIR)/%_paramset.o)
	rm -f $(TARGETS:%=$(OSDI_DIR)/%_paramset.osdi)
	rm -f $(OSDI_BUNDLE)
	rm -f $(TARGETS:%=%_paramset.dump.va)

# Help
help:
	@echo "Build Verilog-AMS Paramset Plugins"
	@echo ""
	@echo "Targets:"
	@echo "  all          - Build all Verilog-AMS paramset plugins (default)"
	@echo "  clean        - Remove all build artifacts"
	@echo "  <model>      - Build specific model plugin"
	@echo "  dump-<model> - Dump model as Verilog-A module"
	@echo "  osdi         - Build all OSDI paramset plugins directly from source"
	@echo "  osdi-bundle  - Build all OSDI paramsets into one sg13g2.osdi file"
	@echo "  osdi-<model> - Build one OSDI paramset plugin directly from source"
	@echo ""
	@echo "Models:"
	@for target in $(TARGETS); do echo "  $$target"; done

.PHONY: clean all osdi osdi-bundle $(TARGETS) $(TARGETS:%=dump-%) $(TARGETS:%=osdi-%) help
