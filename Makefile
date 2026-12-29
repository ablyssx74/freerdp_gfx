# Builds freerdp_gfx: Haiku's FreeRDP window with the graphics pipeline connected. Needs freerdp_devel (the headers);
# it links with the system's FreeRDP libraries.
#   make            build/freerdp_gfx
#   make package    build/freerdp_gfx-<version>-<revision>-<arch>.hpkg
# On 32-bit Haiku it needs freerdp_x86_devel and the newer compiler: setarch x86 make package
VERSION := $(shell tr -d 'v\n' < VERSION)
REVISION ?= 1
ifeq ($(shell getarch),x86_64)
ARCH := x86_64
SECONDARY :=
LIBSUBDIR :=
else ifeq ($(shell getarch),x86)
ARCH := x86_gcc2
SECONDARY := _x86
LIBSUBDIR := /x86
else
$(error on 32-bit Haiku run: setarch x86 make)
endif
HEADERS ?= /boot/system/develop/headers$(LIBSUBDIR)
LIBDIR ?= /boot/system/lib$(LIBSUBDIR)
SRCS := $(wildcard client/Haiku/*.cpp)

build/freerdp_gfx: $(SRCS) $(wildcard client/Haiku/*.h) client/Haiku/haiku_resources.rdef
	mkdir -p build
	$(CXX) -O2 -Wall -Iclient/Haiku -I$(HEADERS)/freerdp2 -I$(HEADERS)/winpr2 $(SRCS) -o $@ \
		$(LIBDIR)/libfreerdp-client2.so.2 $(LIBDIR)/libfreerdp2.so.2 $(LIBDIR)/libwinpr2.so.2 -lbe -lnetwork -ltranslation -lmedia
	rc -o build/freerdp_gfx.rsrc client/Haiku/haiku_resources.rdef
	xres -o $@ build/freerdp_gfx.rsrc
	mimeset -f $@

package: build/freerdp_gfx
	rm -rf build/pkg
	mkdir -p build/pkg/apps build/pkg/bin build/pkg/data/licenses build/pkg/data/deskbar/menu/Applications
	# in apps, where drawers and launchers look, with a link for Terminal
	cp build/freerdp_gfx build/pkg/apps/
	ln -s ../apps/freerdp_gfx build/pkg/bin/freerdp_gfx
	ln -s ../../../../apps/freerdp_gfx "build/pkg/data/deskbar/menu/Applications/FreeRDP GFX"
	cp LICENSE build/pkg/data/licenses/freerdp_gfx-Apache-2.0
	sed -e 's/@VERSION@/$(VERSION)/g' -e 's/@REVISION@/$(REVISION)/g' -e 's/@ARCH@/$(ARCH)/g' \
		-e 's/@SECONDARY@/$(SECONDARY)/g' PackageInfo.in > build/pkg/.PackageInfo
	package create -C build/pkg build/freerdp_gfx-$(VERSION)-$(REVISION)-$(ARCH).hpkg

clean:
	rm -rf build

.PHONY: package clean
