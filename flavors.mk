ifeq ($(FLAVOR),q3a)
TARGET := ioquake3_gc
BUILD := build
FLAVOR_CFLAGS := -DBASEGAME=\"baseq3\"
else ifeq ($(FLAVOR),oa)
TARGET := ioquake3_gc_oa
BUILD := build_oa
FLAVOR_CFLAGS := -DBASEGAME=\"baseoa\" -DSTANDALONE
else ifeq ($(FLAVOR),classic)
TARGET := ioquake3_gc_classic
BUILD := build_classic
GC_LOCAL_PLAYERS ?= 4
FLAVOR_CFLAGS := -DBASEGAME=\"baseq3\" -DGC_CLASSIC -DUSE_PROTOCOL_43 -DUSE_SPLITSCREEN -DGC_LOCAL_PLAYERS=$(GC_LOCAL_PLAYERS)
else
$(error Unknown FLAVOR "$(FLAVOR)": use q3a, oa or classic)
endif
