# Aurora system build without Python (1.1 "self-hosting", D-1.1-1).
#
# Builds what `python tools/build.py build --variant release` builds - the
# kernel, the sysroot (newlib, libaurora, BearSSL), every user program, the
# ports, the desktop, the initramfs and the boot image - with GNU make, the
# LLVM tools and abt (tools/native/abt.c). Aurora runs it on itself
# (tools/selfhost/selfhost.sh); tools/selfhost_test.py checks that the
# result is byte-identical to the host build.
#
#   make -f tools/selfhost/build.mk [-jN] ROOT=/work/src \
#        CLANG=... LLD=... LLVM_AR=... HOSTCC="..." BUILD_ID=... [SOURCE_DATE_EPOCH=...]
#   make -f tools/selfhost/build.mk CONFIG=/work/toolchain/config.mk ...   (on Aurora)
#
# Lists that tools/build.py and tools/userland.py also hold are marked
# "same as"; the host comparison (tools/selfhost_test.py --host) fails if
# they drift apart. Recipes never need a shell: flags go through response
# files (clang --rsp-quoting=posix), so make runs each command directly.

# A toolchain's settings (CLANG, LLD, LLVM_AR, HOSTCC, SHELL) as a makefile
# fragment: the Aurora toolchain package ships one (tools/toolchain.py package).
ifdef CONFIG
include $(CONFIG)
endif

ROOT ?= $(CURDIR)
VARIANT ?= release
B := $(ROOT)/build
V := $(B)/$(VARIANT)
TP := $(ROOT)/third_party
SYSROOT := $(B)/sysroot

CLANG ?= clang
LLD ?= ld.lld
LLVM_AR ?= llvm-ar
HOSTCC ?= cc
BUILD_ID ?= local

# Same pins as tools/fetch_deps.py.
NEWLIB := $(TP)/newlib-4.6.0.20260123
LUA := $(TP)/lua-5.4.9
BEARSSL := $(TP)/bearssl-0.6
LIMINE := $(TP)/limine-12.9.3
DEJAVU := $(TP)/dejavu-2.37
STB := $(TP)/stb_truetype-1.26-6e9f34d
CACERT := $(TP)/cacert-2025-09-09
ZLIB := $(TP)/zlib-1.3.1
GMAKE := $(TP)/make-4.4.1

EXE ?=
ABT := $(B)/host-tools/abt$(EXE)
LIMINE_TOOL := $(B)/host-tools/limine$(EXE)
empty :=
space := $(empty) $(empty)
define newline


endef

.PHONY: all image kernel sysroot user tools
all: image

# ---- host tools ------------------------------------------------------------

ZLIB_SRCS := $(addprefix $(ZLIB)/,adler32.c crc32.c deflate.c trees.c zutil.c compress.c)

$(ABT): $(ROOT)/tools/native/abt.c $(ZLIB_SRCS)
	$(HOSTCC) -O2 -std=c11 -I $(ZLIB) $(ROOT)/tools/native/abt.c $(ZLIB_SRCS) -o $@

$(LIMINE_TOOL): $(LIMINE)/limine.c | $(ABT)
	$(HOSTCC) -O2 -std=c99 -I $(LIMINE) $(LIMINE)/limine.c -o $@

# `make -f build.mk tools` first (with $(B)/host-tools already created): the rest of this file runs abt while it is
# read (file lists, response files).
tools: $(ABT) $(LIMINE_TOOL)

ifneq ($(MAKECMDGOALS),tools)
ifeq ($(wildcard $(ABT)),)
$(error $(ABT) is missing; run `make -f tools/selfhost/build.mk tools` first)
endif
VERSION := $(shell $(ABT) pyconst $(ROOT)/tools/build.py VERSION)
RESDIR := $(shell $(CLANG) -print-resource-dir)

# ---- flags (same as tools/aurora_env.py repro_flags, userland.target_flags) -

REPRO := -ffile-prefix-map=$(ROOT)=. -ffile-prefix-map=$(RESDIR)=/clang-resource -fdebug-compilation-dir=.
TARGET_FLAGS := --target=x86_64-unknown-none-elf -D__aurora__ -fPIE -fno-stack-protector -fno-stack-check \
  -ffunction-sections -fdata-sections -fno-omit-frame-pointer -nostdlibinc -isystem $(SYSROOT)/include \
  -O2 -g $(REPRO)

# same as build.py KERNEL_CFLAGS (release variant: no instrumentation)
KERNEL_FLAGS := --target=x86_64-unknown-none-elf -std=c11 -ffreestanding -nostdlibinc -fno-builtin-printf \
  -fstack-protector-strong -mstack-protector-guard=global -fno-stack-check -fno-pic -fno-pie \
  -mno-red-zone -mcmodel=kernel -mgeneral-regs-only -mno-mmx -mno-sse -mno-sse2 -mno-80387 \
  -fno-omit-frame-pointer -fno-strict-aliasing -fwrapv -O2 -g \
  -Wall -Wextra -Wno-unused-parameter -Wvla -Wshadow \
  -Werror=implicit-function-declaration -Werror=return-type \
  -Werror=incompatible-pointer-types -Werror=int-conversion \
  $(REPRO) -DAURORA_VERSION=\"$(VERSION)\" -DAURORA_BUILD_ID=\"$(BUILD_ID)\" -DAURORA_VARIANT=\"$(VARIANT)\" \
  -I$(ROOT)/kernel/include -I$(ROOT)/kernel -I$(V)/gen

# same as userland.NEWLIB_DEFINES
NEWLIB_FLAGS := $(TARGET_FLAGS) -D_COMPILING_NEWLIB -D_LIBC -DHAVE_NANOSLEEP -DHAVE_FCNTL -DHAVE_RENAME \
  -D_NO_GETCWD -DSIGNAL_PROVIDED -fno-builtin -w
LIBC_FLAGS := $(TARGET_FLAGS) -std=gnu11 -Wall -Wextra -Wno-unused-parameter -Werror=implicit-function-declaration \
  -I $(ROOT)/user/libc/src
BEARSSL_FLAGS := $(TARGET_FLAGS) -std=gnu99 -w -I $(BEARSSL)/inc -I $(BEARSSL)/src
USER_FLAGS := $(TARGET_FLAGS) -std=gnu11 -Wall -Wextra -Wno-unused-parameter -Werror=implicit-function-declaration \
  -Werror=return-type -Werror=incompatible-pointer-types -Werror=int-conversion -DAURORA_VERSION=\"$(VERSION)\"
USER_KFLAGS := $(USER_FLAGS) -DAURORA_HOST=1 -I $(ROOT)/kernel/include -I $(ROOT)/kernel
LUA_FLAGS := $(TARGET_FLAGS) -std=gnu99 -DLUA_USE_POSIX -w
MAKE_FLAGS := $(TARGET_FLAGS) -std=gnu11 -w -D_GNU_SOURCE -DHAVE_CONFIG_H -DLIBDIR=\"/system/lib\" \
  -DINCLUDEDIR=\"/system/include\" -DLOCALEDIR=\"/system/share/locale\" -I $(ROOT)/user/ports/make \
  -I $(V)/ports/make/include -I $(GMAKE)/src -I $(GMAKE)/lib
GUI_FLAGS := $(USER_FLAGS) -DAURORA_HOST=1 -DAURORA_GUI=1 -I $(ROOT)/user/gui/include -I $(ROOT)/kernel/include \
  -I $(V)/gen -I $(STB)

RSP := $(V)/rsp
# $(call rsp,name,flags): a response file for clang (written at parse time)
define rsp
$(shell $(ABT) mkdir $(RSP))$(file >$(RSP)/$(1).rsp,$(2))$(RSP)/$(1).rsp
endef
KERNEL_RSP := $(call rsp,kernel,$(KERNEL_FLAGS))
NEWLIB_RSP := $(call rsp,newlib,$(NEWLIB_FLAGS))
LIBC_RSP := $(call rsp,libc,$(LIBC_FLAGS))
BEARSSL_RSP := $(call rsp,bearssl,$(BEARSSL_FLAGS))
USER_RSP := $(call rsp,user,$(USER_FLAGS))
USER_KRSP := $(call rsp,userk,$(USER_KFLAGS))
LUA_RSP := $(call rsp,lua,$(LUA_FLAGS))
MAKE_RSP := $(call rsp,make,$(MAKE_FLAGS))
GUI_RSP := $(call rsp,gui,$(GUI_FLAGS))
CC_RSP = $(CLANG) --rsp-quoting=posix @$(1)

# ---- generated sources -------------------------------------------------------

ASSETS_C := $(V)/gen/assets.c
$(ASSETS_C): $(ROOT)/assets/fonts/spleen-8x16.bdf $(ROOT)/assets/fonts/spleen-12x24.bdf | $(ABT)
	$(ABT) mkdir $(V)/gen
	$(ABT) assets $(ROOT)/assets/fonts/spleen-8x16.bdf $(ROOT)/assets/fonts/spleen-12x24.bdf $@

# ---- kernel --------------------------------------------------------------------

# same order as build.py build_kernel: sorted .c, then sorted .S, then assets.c
KERNEL_SRCS := $(shell $(ABT) ls $(ROOT)/kernel .c host) $(shell $(ABT) ls $(ROOT)/kernel .S host)
kobj = $(V)/obj/$(subst /,_,$(patsubst $(ROOT)/%,%,$(1))).o
KERNEL_OBJS := $(foreach s,$(KERNEL_SRCS),$(call kobj,$(s))) $(call kobj,$(ASSETS_C))

define kernel_rule
$(call kobj,$(1)): $(1) | $(ASSETS_C)
	$(ABT) mkdir $(V)/obj
	$(call CC_RSP,$(KERNEL_RSP)) -MMD -MF $$@.d -c $(1) -o $$@
endef
$(foreach s,$(KERNEL_SRCS) $(ASSETS_C),$(eval $(call kernel_rule,$(s))))
-include $(KERNEL_OBJS:.o=.o.d)

$(V)/kernel.elf: $(KERNEL_OBJS) $(ROOT)/kernel/linker.ld
	$(LLD) --threads=1 -nostdlib -static -z max-page-size=0x1000 -z noexecstack --build-id=none --no-undefined \
	  -T $(ROOT)/kernel/linker.ld -o $@ $(KERNEL_OBJS)
kernel: $(V)/kernel.elf

# ---- sysroot: newlib, libaurora, BearSSL -------------------------------------------

NEWLIB_HEADERS := $(SYSROOT)/include/.stamp
$(NEWLIB_HEADERS): $(ROOT)/user/libc/newlib.cfg $(wildcard $(ROOT)/user/libc/include/*.h $(ROOT)/user/libc/include/sys/*.h) \
    $(ROOT)/kernel/include/abi/aurora_abi.h | $(ABT)
	$(ABT) newlib-headers $(NEWLIB) $(ROOT)/user/libc/newlib.cfg $(ROOT)/user/libc/include \
	  $(ROOT)/kernel/include/abi/aurora_abi.h $(SYSROOT)/include
	$(ABT) copy $(SYSROOT)/include $(wildcard $(BEARSSL)/inc/*.h)
	$(ABT) touch $@

NEWLIB_OBJ := $(B)/newlib-obj
NEWLIB_MK := $(B)/newlib.mk
NEWLIB_CC := $(call CC_RSP,$(NEWLIB_RSP))
$(NEWLIB_MK): $(ROOT)/user/libc/newlib.cfg | $(ABT)
	$(ABT) mkdir $(NEWLIB_OBJ)
	$(ABT) newlib-mk $(NEWLIB) $(ROOT)/user/libc/newlib.cfg $(NEWLIB_OBJ) $@
include $(NEWLIB_MK)

# same as tools/userland.py archive(): llvm-ar rcs with a response file
define archive
$(file >$(1).rsp,$(2))$(LLVM_AR) rcs $(1) @$(1).rsp
endef
$(SYSROOT)/lib/libc.a: $(NEWLIB_LIBC_OBJS)
	$(ABT) mkdir $(SYSROOT)/lib
	$(ABT) rm $@
	$(call archive,$@,$(NEWLIB_LIBC_OBJS))
$(SYSROOT)/lib/libm.a: $(NEWLIB_LIBM_OBJS)
	$(ABT) mkdir $(SYSROOT)/lib
	$(ABT) rm $@
	$(call archive,$@,$(NEWLIB_LIBM_OBJS))

# same as userland.build_libaurora: sorted src/*.c, src/*.S (not crt0.S), crc32.c
LIBC_SRCS := $(filter-out %/crt0.S,$(sort $(wildcard $(ROOT)/user/libc/src/*.c)) $(sort $(wildcard $(ROOT)/user/libc/src/*.S))) \
  $(ROOT)/kernel/lib/crc32.c
LIBC_OBJ := $(B)/libaurora-obj
LIBC_OBJS := $(foreach s,$(LIBC_SRCS),$(LIBC_OBJ)/$(notdir $(s)).o)
define libc_rule
$(LIBC_OBJ)/$(notdir $(1)).o: $(1) | $(NEWLIB_HEADERS)
	$(ABT) mkdir $(LIBC_OBJ)
	$(call CC_RSP,$(LIBC_RSP)) $(if $(filter %/crc32.c,$(1)),-I $(ROOT)/kernel/include) -c $(1) -o $$@
endef
$(foreach s,$(LIBC_SRCS),$(eval $(call libc_rule,$(s))))
$(SYSROOT)/lib/crt0.o: $(ROOT)/user/libc/src/crt0.S | $(NEWLIB_HEADERS)
	$(ABT) mkdir $(SYSROOT)/lib
	$(call CC_RSP,$(LIBC_RSP)) -c $< -o $@
$(SYSROOT)/lib/libaurora.a: $(LIBC_OBJS)
	$(ABT) mkdir $(SYSROOT)/lib
	$(ABT) rm $@
	$(call archive,$@,$(LIBC_OBJS))

BEARSSL_SRCS := $(shell $(ABT) ls $(BEARSSL)/src .c)
BEARSSL_OBJ := $(B)/bearssl-obj
BEARSSL_OBJS := $(foreach s,$(BEARSSL_SRCS),$(BEARSSL_OBJ)/$(basename $(notdir $(s))).o)
define bearssl_rule
$(BEARSSL_OBJ)/$(basename $(notdir $(1))).o: $(1) | $(NEWLIB_HEADERS)
	$(ABT) mkdir $(BEARSSL_OBJ)
	$(call CC_RSP,$(BEARSSL_RSP)) -c $(1) -o $$@
endef
$(foreach s,$(BEARSSL_SRCS),$(eval $(call bearssl_rule,$(s))))
$(SYSROOT)/lib/libbearssl.a: $(BEARSSL_OBJS)
	$(ABT) mkdir $(SYSROOT)/lib
	$(ABT) rm $@
	$(call archive,$@,$(BEARSSL_OBJS))

SYSROOT_LIBS := $(SYSROOT)/lib/crt0.o $(SYSROOT)/lib/libaurora.a $(SYSROOT)/lib/libc.a $(SYSROOT)/lib/libm.a \
  $(SYSROOT)/lib/libbearssl.a
sysroot: $(SYSROOT_LIBS)

# same as userland.link_program
LINK = $(LLD) --threads=1 -nostdlib -static -pie --no-dynamic-linker -z text -z norelro -z max-page-size=0x1000 \
  -z noexecstack --build-id=none --hash-style=sysv --gc-sections --no-undefined --strip-debug \
  -T $(ROOT)/user/linker.ld -o $(1) $(SYSROOT)/lib/crt0.o $(2) --start-group $(SYSROOT)/lib/libaurora.a \
  $(SYSROOT)/lib/libc.a $(SYSROOT)/lib/libm.a $(SYSROOT)/lib/libbearssl.a --end-group

# ---- user programs ------------------------------------------------------------------

UOBJ := $(V)/user/obj
uobj = $(UOBJ)/$(subst /,_,$(patsubst $(ROOT)/%,%,$(1))).o
USER_PROGS := $(basename $(notdir $(sort $(wildcard $(ROOT)/user/bin/*.c))))
# same as build.py USER_SHARED
USER_SHARED_install := $(ROOT)/kernel/fs/gpt.c $(ROOT)/kernel/fs/fat32.c
# same as build.py USER_ZLIB, USER_ZLIB_SOURCES
USER_ZLIB := git
USER_ZLIB_SOURCES := $(addprefix $(ZLIB)/,adler32.c compress.c crc32.c deflate.c inffast.c inflate.c inftrees.c \
  trees.c uncompr.c zutil.c)
USER_ZRSP := $(call rsp,userz,$(USER_FLAGS) -I $(ZLIB))
USER_ZLIBRSP := $(call rsp,zlib,$(USER_FLAGS) -w -I $(ZLIB))

define user_obj_rule
$(call uobj,$(1)): $(1) | $(NEWLIB_HEADERS)
	$(ABT) mkdir $(UOBJ)
	$(call CC_RSP,$(2)) -MMD -MF $$@.d -c $(1) -o $$@
endef
$(foreach z,$(USER_ZLIB_SOURCES),$(eval $(call user_obj_rule,$(z),$(USER_ZLIBRSP))))
user_main_rsp = $(if $(USER_SHARED_$(1)),$(USER_KRSP),$(if $(filter $(1),$(USER_ZLIB)),$(USER_ZRSP),$(USER_RSP)))
user_objs = $(call uobj,$(ROOT)/user/bin/$(1).c) $(foreach k,$(USER_SHARED_$(1)),$(call uobj,$(k))) \
  $(if $(filter $(1),$(USER_ZLIB)),$(foreach z,$(USER_ZLIB_SOURCES),$(call uobj,$(z))))
define user_prog_rule
$(eval $(call user_obj_rule,$(ROOT)/user/bin/$(1).c,$(call user_main_rsp,$(1))))
$(foreach k,$(USER_SHARED_$(1)),$(eval $(call user_obj_rule,$(k),$(USER_KRSP))))
$(V)/user/$(1): $(call user_objs,$(1)) $(SYSROOT_LIBS)
	$$(call LINK,$$@,$(call user_objs,$(1)))
endef
$(foreach p,$(USER_PROGS),$(eval $(call user_prog_rule,$(p))))
-include $(wildcard $(UOBJ)/*.d)

# Lua (same as userland.build_ports)
LUA_SRCS := $(filter-out %/luac.c,$(sort $(wildcard $(LUA)/src/*.c)))
LUA_OBJS := $(foreach s,$(LUA_SRCS),$(V)/ports/lua/$(basename $(notdir $(s))).o)
define lua_rule
$(V)/ports/lua/$(basename $(notdir $(1))).o: $(1) | $(NEWLIB_HEADERS)
	$(ABT) mkdir $(V)/ports/lua
	$(call CC_RSP,$(LUA_RSP)) -c $(1) -o $$@
endef
$(foreach s,$(LUA_SRCS),$(eval $(call lua_rule,$(s))))
$(V)/user/lua: $(LUA_OBJS) $(SYSROOT_LIBS)
	$(call LINK,$@,$(LUA_OBJS))

# GNU make (same as userland.MAKE_SOURCES)
MAKE_SRCS := $(addprefix $(GMAKE)/src/,$(addsuffix .c,ar arscan commands default dir expand file function getopt \
  getopt1 guile hash implicit job load loadapi main misc output read remake rule shuffle signame strcache variable \
  version vpath posixos remote-stub)) $(addprefix $(GMAKE)/lib/,$(addsuffix .c,fnmatch glob getloadavg findprog-in \
  concat-filename))
MAKE_OBJS := $(foreach s,$(MAKE_SRCS),$(V)/ports/make/$(basename $(notdir $(s))).o)
MAKE_GEN := $(V)/ports/make/include/glob.h
$(MAKE_GEN): $(GMAKE)/lib/glob.in.h $(GMAKE)/lib/fnmatch.in.h | $(ABT)
	$(ABT) mkdir $(V)/ports/make/include
	$(ABT) copyas $(GMAKE)/lib/glob.in.h $(V)/ports/make/include/glob.h
	$(ABT) copyas $(GMAKE)/lib/fnmatch.in.h $(V)/ports/make/include/fnmatch.h
define make_rule
$(V)/ports/make/$(basename $(notdir $(1))).o: $(1) $(ROOT)/user/ports/make/config.h | $(NEWLIB_HEADERS) $(MAKE_GEN)
	$(call CC_RSP,$(MAKE_RSP)) -c $(1) -o $$@
endef
$(foreach s,$(MAKE_SRCS),$(eval $(call make_rule,$(s))))
$(V)/user/make: $(MAKE_OBJS) $(SYSROOT_LIBS)
	$(call LINK,$@,$(MAKE_OBJS))

# ---- the desktop (same as build.py GUI_SHARED, GUI_APPS, build_gui) ---------------

GOBJ := $(V)/user/gui/obj
gobj = $(GOBJ)/$(subst /,_,$(patsubst $(ROOT)/%,%,$(1))).o
GUI_SHARED := $(addprefix $(ROOT)/,kernel/graphics/rect.c kernel/graphics/surface.c kernel/graphics/font_check.c \
  kernel/lib/format.c kernel/fs/path.c kernel/lib/string.c)
GUI_APPS := terminal notes files settings welcome
GUI_COMMON := $(GUI_SHARED) $(ASSETS_C) $(sort $(wildcard $(ROOT)/user/gui/common/*.c))
GUI_LIB := $(sort $(wildcard $(ROOT)/user/gui/lib/*.c))
GUI_SERVER := $(sort $(wildcard $(ROOT)/user/gui/server/*.c))
GUI_ALL := $(GUI_COMMON) $(GUI_LIB) $(GUI_SERVER) $(foreach a,$(GUI_APPS),$(sort $(wildcard $(ROOT)/user/gui/apps/$(a)/*.c)))
define gui_obj_rule
$(call gobj,$(1)): $(1) | $(NEWLIB_HEADERS) $(ASSETS_C)
	$(ABT) mkdir $(GOBJ)
	$(call CC_RSP,$(GUI_RSP)) -MMD -MF $$@.d -c $(1) -o $$@
endef
$(foreach s,$(sort $(GUI_ALL)),$(eval $(call gui_obj_rule,$(s))))
-include $(wildcard $(GOBJ)/*.d)
gobjs = $(foreach s,$(1),$(call gobj,$(s)))
$(V)/user/gui/display: $(call gobjs,$(GUI_SERVER) $(GUI_COMMON)) $(SYSROOT_LIBS)
	$(call LINK,$@,$(call gobjs,$(GUI_SERVER) $(GUI_COMMON)))
define gui_app_rule
$(V)/user/gui/$(1): $(call gobjs,$(sort $(wildcard $(ROOT)/user/gui/apps/$(1)/*.c)) $(GUI_LIB) $(GUI_COMMON)) $(SYSROOT_LIBS)
	$$(call LINK,$$@,$(call gobjs,$(sort $(wildcard $(ROOT)/user/gui/apps/$(1)/*.c)) $(GUI_LIB) $(GUI_COMMON)))
endef
$(foreach a,$(GUI_APPS),$(eval $(call gui_app_rule,$(a))))

PROGRAMS := $(addprefix $(V)/user/,$(USER_PROGS) lua make) $(addprefix $(V)/user/gui/,display $(GUI_APPS))
user: $(PROGRAMS)

# ---- initramfs and image (same as build.py build_initramfs, build_image) ------------

$(V)/gen/lua-LICENSE.txt: $(LUA)/src/lua.h | $(ABT)
	$(ABT) license-lua $< $@
$(V)/gen/stb_truetype-LICENSE.txt: $(STB)/stb_truetype.h | $(ABT)
	$(ABT) license-stb $< $@
$(V)/gen/test.wav: | $(ABT)
	$(ABT) mkdir $(V)/gen
	$(ABT) wav $@

INITRAMFS_LIST := \
  $(foreach p,$(USER_PROGS) lua make,system/bin/$(p)=$(V)/user/$(p)) \
  $(foreach p,display $(GUI_APPS),system/bin/$(p)=$(V)/user/gui/$(p)) \
  system/licenses/newlib-COPYING.NEWLIB=$(NEWLIB)/COPYING.NEWLIB \
  system/etc/cacert.pem=$(CACERT)/cacert.pem \
  system/licenses/bearssl-LICENSE.txt=$(BEARSSL)/LICENSE.txt \
  system/licenses/lua-LICENSE.txt=$(V)/gen/lua-LICENSE.txt \
  system/fonts/DejaVuSans.ttf=$(DEJAVU)/ttf/DejaVuSans.ttf \
  system/fonts/DejaVuSans-Bold.ttf=$(DEJAVU)/ttf/DejaVuSans-Bold.ttf \
  system/fonts/DejaVuSansMono.ttf=$(DEJAVU)/ttf/DejaVuSansMono.ttf \
  system/licenses/dejavu-LICENSE.txt=$(DEJAVU)/LICENSE \
  system/licenses/stb_truetype-LICENSE.txt=$(V)/gen/stb_truetype-LICENSE.txt \
  system/licenses/make-COPYING=$(GMAKE)/COPYING \
  system/share/sounds/test.wav=$(V)/gen/test.wav \
  system/boot/BOOTX64.EFI=$(LIMINE)/BOOTX64.EFI \
  system/licenses/limine-LICENSE.txt=$(LIMINE)/LICENSE

$(V)/initramfs.img: $(PROGRAMS) $(V)/gen/lua-LICENSE.txt $(V)/gen/stb_truetype-LICENSE.txt $(V)/gen/test.wav \
    $(shell $(ABT) ls $(ROOT)/initramfs "")
	$(file >$(V)/initramfs.list,$(subst $(space),$(newline),$(INITRAMFS_LIST)))
	$(ABT) initramfs $@ $(ROOT)/initramfs $(V)/initramfs.list

IMAGE_LIST := EFI/BOOT/BOOTX64.EFI=$(LIMINE)/BOOTX64.EFI \
  boot/limine/limine-bios.sys=$(LIMINE)/limine-bios.sys \
  boot/limine/limine.conf=$(ROOT)/boot/limine.conf \
  boot/aurora/kernel.elf=$(V)/kernel.elf \
  boot/aurora/initramfs.img=$(V)/initramfs.img

$(V)/aurora.img: $(V)/kernel.elf $(V)/initramfs.img $(ROOT)/boot/limine.conf $(LIMINE_TOOL)
	$(file >$(V)/image.list,$(subst $(space),$(newline),$(IMAGE_LIST)))
	$(ABT) mkfat $@ $(V)/image.list
	$(LIMINE_TOOL) bios-install $@

image: $(V)/aurora.img

endif # not `tools`
