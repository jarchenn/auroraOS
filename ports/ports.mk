# Aurora ports tree driver (1.2, docs/ports.md).
#
# Builds one port from its Portfile with GNU make, clang and ld.lld, on
# Aurora or on the build host (tools/ports.py runs it for every port):
#
#   make -f ports/ports.mk PORT=zlib PORTSDIR=... DISTDIR=... WORK=... \
#        STAGE=... SYSROOT=... CLANG=... LLD=... PORTTOOL=...
#
# Steps, each a file target so a rerun only redoes what changed:
#   1. verify   `port verify` checks the distfile's SHA-256 (the build stops
#               on a mismatch: nothing is extracted from an unverified file)
#   2. extract  `port extract` unpacks it into $(WORK)/$(PORT)
#   3. patch    `port patch` applies each of PATCHES in order (exact hunks)
#   4. build    every SRCS of every SHLIBS / PROGRAMS entry is compiled; a
#               shared library is linked with -shared, a program as a
#               dynamically linked PIE against /system/lib/libc.so (and the
#               port's own libraries), lazily bound like everything else
#   5. stage    results are copied to $(STAGE)/bin and $(STAGE)/lib
# Recipes never need a shell (one command per line, response files for long
# lists), as in tools/selfhost/build.mk.
#
# A Portfile sets: NAME VERSION DISTFILE URL SHA256 WRKSRC [PATCHES]
# [COPIES FROM:TO...] [CFLAGS_PORT] [SHLIBS] [PROGRAMS] and, per entry X, X_SRCS (relative to
# WRKSRC) and optionally X_LIBS (names of SHLIBS entries it links with; for
# a library they become its DT_NEEDED entries). A program named like one
# of the port's libraries is written "./name" (it still installs as bin/name).
# ports/<port>/files is on the include path (hand-written config headers
# replace configure). CFLAGS_PORT may refer to $(SRC) if set with "=".
# Shared libraries use initial-exec TLS: ld.so lays out static TLS only.

PORTSDIR ?= ports
include $(PORTSDIR)/$(PORT)/Portfile

W := $(WORK)/$(PORT)
SRC := $(W)/$(WRKSRC)
OBJ := $(W)/obj
EXTRACTED := $(W)/.extracted
TARGET := --target=x86_64-unknown-none-elf -D__aurora__ -fno-stack-protector -fno-stack-check \
  -ffunction-sections -fdata-sections -fno-omit-frame-pointer -nostdlibinc -isystem $(SYSROOT)/include -O2 \
  -ffile-prefix-map=$(W)=/ports/$(PORT)
CFLAGS_ALL := $(TARGET) -w -I $(PORTSDIR)/$(PORT)/files -I $(SRC) $(CFLAGS_PORT)
LDFLAGS_DYN := -z text -z norelro -z max-page-size=0x1000 -z noexecstack --build-id=none --hash-style=sysv \
  --strip-all

.PHONY: all
all: $(foreach p,$(PROGRAMS),$(STAGE)/bin/$(p)) $(foreach l,$(SHLIBS),$(STAGE)/lib/lib$(l).so)

$(EXTRACTED): $(DISTDIR)/$(DISTFILE) $(PORTSDIR)/$(PORT)/Portfile $(PORTSDIR)/ports.mk $(addprefix $(PORTSDIR)/$(PORT)/,$(PATCHES))
	$(PORTTOOL) verify $(DISTDIR)/$(DISTFILE) $(SHA256)
	$(PORTTOOL) extract $(DISTDIR)/$(DISTFILE) $(W)
	$(foreach p,$(PATCHES),$(PORTTOOL) patch $(SRC) $(PORTSDIR)/$(PORT)/$(p)$(newline))
	$(foreach c,$(COPIES),$(PORTTOOL) copy $(SRC)/$(word 1,$(subst :, ,$(c))) $(SRC)/$(word 2,$(subst :, ,$(c)))$(newline))
	$(PORTTOOL) stamp $@

define newline


endef

oname = $(OBJ)/$(1)/$(subst /,_,$(2)).o

# $(call compile,entry,src,extra flags)
define compile_rule
$(call oname,$(1),$(2)): $(EXTRACTED)
	$(PORTTOOL) mkdir $(OBJ)/$(1)
	$(CLANG) $(CFLAGS_ALL) $(3) -c $(SRC)/$(2) -o $$@
endef

define shlib_rule
$(foreach s,$($(1)_SRCS),$(eval $(call compile_rule,lib$(1),$(s),-fPIC -ftls-model=initial-exec)))
$(STAGE)/lib/lib$(1).so: $(foreach s,$($(1)_SRCS),$(call oname,lib$(1),$(s))) $(foreach l,$($(1)_LIBS),$(STAGE)/lib/lib$(l).so)
	$(PORTTOOL) mkdir $(STAGE)/lib
	$$(file >$(OBJ)/lib$(1).rsp,$(foreach s,$($(1)_SRCS),$(call oname,lib$(1),$(s))))
	$(LLD) -shared -soname lib$(1).so $(LDFLAGS_DYN) -o $$@ @$(OBJ)/lib$(1).rsp \
	  $(foreach l,$($(1)_LIBS),$(STAGE)/lib/lib$(l).so) $(SYSROOT)/lib/libc.so
endef

define prog_rule
$(foreach s,$($(1)_SRCS),$(eval $(call compile_rule,$(1),$(s),-fPIE)))
$(STAGE)/bin/$(1): $(foreach s,$($(1)_SRCS),$(call oname,$(1),$(s))) $(foreach l,$($(1)_LIBS),$(STAGE)/lib/lib$(l).so)
	$(PORTTOOL) mkdir $(STAGE)/bin
	$$(file >$(OBJ)/$(1).rsp,$(foreach s,$($(1)_SRCS),$(call oname,$(1),$(s))))
	$(LLD) -pie --dynamic-linker /system/lib/ld.so $(LDFLAGS_DYN) --gc-sections --no-undefined -o $$@ \
	  $(SYSROOT)/lib/crt0.o @$(OBJ)/$(1).rsp $(foreach l,$($(1)_LIBS),$(STAGE)/lib/lib$(l).so) $(SYSROOT)/lib/libc.so
endef

$(foreach l,$(SHLIBS),$(eval $(call shlib_rule,$(l))))
$(foreach p,$(PROGRAMS),$(eval $(call prog_rule,$(p))))
