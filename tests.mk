# Linux makefile for Ascend Maps tests

TARGET ?= tests.out
DEBUG ?= 1
BUILDDIR ?= build/Debug

include deps/ulib/make/shared.mk

DEFS += LOG_LEVEL=3

## modules
include tangram-es/core/module.mk
include tangram-es/tests/module.mk

# libglvnd's libOpenGL if available, else plain libGL (e.g. Alpine: mesa w/o libglvnd)
GL_LIBS := $(shell pkg-config --exists opengl && echo -lOpenGL || echo -lGL)
LIBS = -pthread $(GL_LIBS) -lfontconfig -lcurl
DEFS += TANGRAM_LINUX

include deps/ulib/make/unix.mk

.DEFAULT_GOAL := run

.PHONY: run

run: all
	$(BUILDDIR)/$(TARGET)


# Old ideas for combining with main Makefile
#
# # with $(SOURCES_VAR) = ... in add_module.mk; otherwise, TANGRAM_SOURCES := SOURCES \n SOURCES = ""
# SOURCES_VAR=TANGRAM_SOURCES
# include tangram-es/core/module.mk
#
# SOURCES_VAR=TANGRAM_TEST_SOURCES
# include tangram-es/tests/module.mk
#
# SOURCES_VAR=SOURCES
# ...
#
#
# TEST_SOURCES = $(TANGRAM_SOURCES) $(TANGRAM_TEST_SOURCES)
#
# SOURCES = $(TANGRAM_SOURCES) $(PLATFORM_SOURCES) $(APP_SOURCES)
#
# # for deps
# ALL_SOURCES = $(TANGRAM_SOURCES) $(TANGRAM_TEST_SOURCES) $(PLATFORM_SOURCES) $(APP_SOURCES)
#
#
# OBJ=$($(basename $(SOURCES)):%=$(OBJDIR)/%.o)
# TEST_OBJ=$($(basename $(TEST_SOURCES)):%=$(OBJDIR)/%.o)
# DEPS=$($(basename $(ALL_SOURCES)):%=$(OBJDIR)/%.d)
#
#
# all: $(TGT)
#
# tests: $(TESTS_TGT)
#
# TGT=$(BUILDDIR)/$(TARGET)
# TEST_TGT=$(BUILDDIR)/$(TEST_TARGET)
#
# $(TGT): $(OBJ)
# 	$(LD) -o $@ $^ $(LDFLAGS) $(LIBS)
#
# $(TESTS_TGT): $(TEST_OBJ)
# 	$(LD) -o $@ $^ $(LDFLAGS) $(LIBS)
#
#
# LINK_CMD=$(LD) -o $@ $^ $(LDFLAGS) $(LIBS)
#
# all: $(BUILDDIR)/$(TARGET)
# $(BUILDDIR)/$(TARGET): $($(basename $(SOURCES)):%=$(OBJDIR)/%.o)
# 	$(LINK_CMD)
#
# tests: $(BUILDDIR)/$(TEST_TARGET)
# $(BUILDDIR)/$(TEST_TARGET): $($(basename $(TEST_SOURCES)):%=$(OBJDIR)/%.o)
# 	$(LINK_CMD)
#
