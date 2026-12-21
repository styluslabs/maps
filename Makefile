# cross-platform C/C++ makefile for Ascend Maps

TARGET = ascend

DEBUG ?= 0
ifneq ($(DEBUG), 0)
  BUILDTYPE = Debug
else
  BUILDTYPE = Release
endif

# don't use backslash in Windows BUILDDIR, breaks make dependencies
UNAME_S := $(shell uname -s)
ifneq ($(ANDROID),)
  BUILDDIR ?= build/Android$(BUILDTYPE)
else ifneq ($(IOS),)
  # on macOS, Xcode project (app/ios/maps.xcodeproj) links build/Release/libascend.a
  ifeq ($(UNAME_S),Darwin)
    BUILDDIR ?= build/$(BUILDTYPE)
  else
    BUILDDIR ?= build/Ios$(BUILDTYPE)
  endif
else ifeq ($(UNAME_S),Darwin)
  BUILDDIR ?= build/Mac$(BUILDTYPE)
else
  BUILDDIR ?= build/$(BUILDTYPE)
endif

include deps/ulib/make/shared.mk

# LOG_LEVEL can be overridden, e.g. make LOG_LEVEL=3 for verbose release build
ifneq ($(DEBUG),0)
  LOG_LEVEL ?= 3
else
  LOG_LEVEL ?= 2
  #DEFS += GLM_FORCE_INTRINSICS
endif
DEFS += LOG_LEVEL=$(LOG_LEVEL)

# version from git tags (GIT_REV, GIT_DATE, GIT_DESCRIBE, VERSION_CODE, ...; see version.mk): alpha and beta tags
#  count as releases, since earlier releases' version codes counted them; keep in sync w/ app/android/gww and
#  .github/rbtlog recipe
RELEASE_TAGS = v* alpha* beta*
include deps/ulib/make/version.mk
# app version for iOS and macOS bundles (CFBundleShortVersionString): keep in sync w/ MARKETING_VERSION in Xcode
#  project
MARKETING_VERSION = 1.4.1
## common modules
include tangram-es/core/module.mk
include module.mk


ifeq ($(OS),Windows_NT)
# Windows
CURL_BASE ?= ../curl
# curl from CURL_BASE (CMake build dir build/), built w/ CURL_STATIC_CRT=ON (/MT, as ascend) so libcurl.dll doesn't
#  need the VC++ runtime: by default, ascend links libcurl.dll (import lib libcurl_imp.lib: curl's CMake w/ both
#  BUILD_SHARED_LIBS and BUILD_STATIC_LIBS); CURL_STATIC=1 links static libcurl and zlib (also /MT) into the exe
#  instead (no DLL); CURL_LIB and ZLIB_LIB give the static libs
ifneq ($(CURL_STATIC),)
  CURL_LIB ?= $(CURL_BASE)/build/lib/Release/libcurl.lib
  ZLIB_LIB ?= ../zlib/build/Release/zlibstatic.lib
  CURL_LIBS = $(CURL_LIB) $(ZLIB_LIB) crypt32.lib bcrypt.lib secur32.lib iphlpapi.lib normaliz.lib
  CURL_DEFS = CURL_STATICLIB
  CURL_DLL =
else
  CURL_LIBS = $(CURL_BASE)\build\lib\Release\libcurl_imp.lib
  CURL_DLL = $(CURL_BASE)\build\lib\Release\libcurl.dll
endif

MODULE_BASE := .

MODULE_SOURCES += \
  deps/ugui/platforms/winmain.cpp \
  app/windows/winapp.cpp \
  tangram-es/platforms/windows/src/windowsPlatform.cpp \
  tangram-es/platforms/common/platform_gl.cpp \
  tangram-es/platforms/common/urlClient.cpp \
  deps/nfd/src/nfd_win.cpp \
  deps/nanovgXC/glad/glad.c

MODULE_INC_PUBLIC = deps/nanovgXC tangram-es/platforms/windows/src
MODULE_INC_PRIVATE = app/include tangram-es/platforms/common deps $(CURL_BASE)/include deps/nfd/src/include
MODULE_DEFS_PRIVATE = SVGGUI_NO_SDL $(CURL_DEFS)

include $(ADD_MODULE)

RESOURCES = app/windows/resources.rc
RCFLAGS = /DVERSIONSTR=\"$(GIT_DESCRIBE)\" /DVERSIONCSV="$(VERSION_CSV)"
#/DVERSIONSTR=\"$(MAJORVER).$(MINORVER).$(GITTAGCOUNT)\" /DVERSIONCSV="$(MAJORVER),$(MINORVER),$(GITTAGCOUNT),0"
#INCSYS += ../SDL/include
DEFS += TANGRAM_WINDOWS _USE_MATH_DEFINES UNICODE NOMINMAX FONS_WPATH

# only dependencies under this path will be tracked in .d files; note [\\] must be used for "\"
# ensure that no paths containing spaces are included
DEPENDBASE ?= $(subst /,[\\],$(CURDIR))

# shell32 for ShellExecute; user32 for clipboard fns; imm32 for IME (ugui winmain.cpp); ole32, locationapi for
#  Location API (winapp.cpp)
LIBS = \
  ws2_32.lib \
  shell32.lib \
  user32.lib \
  glu32.lib \
  opengl32.lib \
  gdi32.lib \
  winmm.lib \
  ole32.lib \
  oleaut32.lib \
  advapi32.lib \
  setupapi.lib \
  imm32.lib \
  version.lib \
  locationapi.lib \
  $(CURL_LIBS)

# distribution package
ZIPFILE = $(TARGET)-$(GIT_DESCRIBE)-$(GIT_REV).zip
ZIPDIR = Ascend
DISTRES = \
  assets\config.default.yaml \
  assets\mapsources.default.yaml \
  assets\plugins \
  assets\res \
  assets\scenes \
  assets\shared \
  $(CURL_DLL)
# installer
#WXS = windows/InstallWrite.wxs

include deps/ulib/make/msvc.mk

else ifneq ($(ANDROID),)
# ./gww assembleRelease && cp app/build/outputs/apk/release/app-release.apk . && ./resignapk.sh app-release.apk ~/styluslabs.jks && mv signed_app-release.apk ascend.apk

# System.loadLibrary("droidmaps") in MapsLib.java
TARGET = libdroidmaps.so
# pin NDK version for reproducible builds (ANDROID_NDK_HOME set by Github runner is ignored)
ANDROID_NDK_VERSION ?= 27.3.13750724
ANDROID_NDK_HOME := $(ANDROID_HOME)/ndk/$(ANDROID_NDK_VERSION)
ifeq ($(wildcard $(ANDROID_NDK_HOME)/toolchains),)
  $(error NDK not found at $(ANDROID_NDK_HOME); install with: sdkmanager 'ndk;$(ANDROID_NDK_VERSION)')
endif

# platform
MODULE_BASE := .

MODULE_SOURCES += \
  deps/ugui/platforms/androidApp.cpp \
  app/android/app/src/main/cpp/androidApp.cpp \
  tangram-es/platforms/common/platform_gl.cpp \
  tangram-es/platforms/android/tangram/src/main/cpp/JniHelpers.cpp \
  tangram-es/platforms/android/tangram/src/main/cpp/AndroidPlatform.cpp \
  tangram-es/platforms/android/tangram/src/main/cpp/sqlite_fdvfs.c \
  tangram-es/platforms/android/tangram/src/main/cpp/sqlite3ndk.cpp

MODULE_INC_PRIVATE = app/include tangram-es/platforms/android/tangram/src/main/cpp deps
MODULE_DEFS_PRIVATE = SVGGUI_NO_SDL

include $(ADD_MODULE)

DEFS += TANGRAM_ANDROID
LIBS = android atomic GLESv3 EGL log z jnigraphics

include deps/ulib/make/android.mk

else ifneq ($(IOS),)
# iOS: on macOS, make builds lib (`make IOS=1 lib`) and Xcode (app/ios/maps.xcodeproj) builds the app; on Linux,
#  `make IOS=1` cross builds the app and `make IOS=1 deploy` installs on USB connected device - see deps/ulib/make/ios.mk

MODULE_BASE := .

MODULE_SOURCES += \
  tangram-es/platforms/common/appleAllowedFonts.mm \
  tangram-es/platforms/common/platform_gl.cpp \
  tangram-es/platforms/ios/framework/src/iosPlatform.mm \
  tangram-es/platforms/ios/framework/src/TGURLHandler.mm \
  deps/ugui/platforms/iosApp.mm \
  app/ios/ioshelper.mm \
  app/ios/iosApp.cpp

MODULE_INC_PRIVATE = app/include tangram-es/platforms/common tangram-es/platforms/ios/framework/src deps
MODULE_DEFS_PRIVATE = SVGGUI_NO_SDL

include $(ADD_MODULE)

DEFS += TANGRAM_IOS GLES_SILENCE_DEPRECATION

ifneq ($(IOS),)
# app bundle (Linux cross build; Xcode uses its own settings and generated Info.plist); main() is in
#  deps/ugui/platforms/iosApp.mm
APPDIR = Ascend.app
INFOPLIST = app/ios/Info.plist
IOS_BUNDLE_ID = com.styluslabs.maps
PLISTENV = MARKETING_VERSION=$(MARKETING_VERSION) \
  CURRENT_PROJECT_VERSION=$(VERSION_CODE) MINIMUM_OS_VERSION=$(IOS_MIN)
# only git tracked files from assets/ (desktop app writes cache/, config.yaml, etc. there)
IOSRES_GIT = assets
# app icon: no actool on Linux, so app/ios/actool/ has the output of Xcode 16.2 actool (Assets.car - App Store
#  requires the icon in an asset catalog - and loose PNGs); CFBundleIcons in Info.plist matches its partial.plist.
#  Regenerate on macOS when the icon changes:
#  xcrun actool --app-icon AppIcon --compress-pngs --development-region en --target-device iphone
#   --target-device ipad --minimum-deployment-target 15.0 --platform iphoneos
#   --product-type com.apple.product-type.application --output-partial-info-plist <out>/partial.plist
#   --compile <out> app/ios/maps/Assets.xcassets
IOSRES = app/ios/actool/Assets.car app/ios/actool/AppIcon60x60@2x.png app/ios/actool/AppIcon76x76@2x~ipad.png
XCENT = app/ios/Dev.app.xcent
# entitlements for App Store build (make IOS=1 appstore): no get-task-allow, beta-reports-active for TestFlight
XCENT_DIST = app/ios/AppStore.app.xcent
FRAMEWORKS = Foundation UIKit CoreGraphics OpenGLES QuartzCore CoreLocation CoreMotion Photos PhotosUI StoreKit
endif

include deps/ulib/make/ios.mk

else ifeq ($(UNAME_S),Darwin)
# macOS: `make` builds app bundle build/Mac<Release|Debug>/Ascend.app, `make dmg` the disk image (see
#  deps/ulib/make/mac.mk); platform layer is deps/ugui/platforms/macmain.mm (main() is there)

MODULE_BASE := .

MODULE_SOURCES += \
  deps/ugui/platforms/macmain.mm \
  app/mac/macapp.mm \
  tangram-es/platforms/osx/src/osxPlatform.mm \
  tangram-es/platforms/common/appleAllowedFonts.mm \
  tangram-es/platforms/common/platform_gl.cpp \
  tangram-es/platforms/common/urlClient.cpp \
  deps/nfd/src/nfd_cocoa.m

# UI automation (`ascend --automation <path>`, see app/src/automation.cpp): dev builds only, as Linux
AUTOMATION ?= 1
ifneq ($(PACKAGE_BUILD),)
  AUTOMATION = 0
endif
ifneq ($(AUTOMATION),0)
  MODULE_SOURCES += app/src/automation.cpp deps/ugui/uidriver.cpp
  DEFS += TANGRAM_LABEL_TEXT
endif
PACKAGE_CHECK = if grep -q "UI automation: reading commands" $(TGT); then echo "error: $(TGT) includes UI automation"; exit 1; fi

MODULE_INC_PUBLIC = tangram-es/platforms/osx/src
MODULE_INC_PRIVATE = app/include tangram-es/platforms/common deps/nfd/src/include deps deps/nanovgXC
MODULE_DEFS_PRIVATE = SVGGUI_NO_SDL

include $(ADD_MODULE)

# nfd_cocoa.m uses manual reference counting
$(OBJDIR)/$(MODULE_BASE)/deps/nfd/src/nfd_cocoa.$(OBJEXT): OBJCFLAGS += -fno-objc-arc

DEFS += TANGRAM_OSX GL_SILENCE_DEPRECATION
MACOS_MIN = 11.0
FRAMEWORKS = Cocoa OpenGL QuartzCore CoreText CoreLocation UniformTypeIdentifiers
LIBS = -lcurl -lz

# app bundle
APPDIR = Ascend.app
INFOPLIST = app/mac/Info.plist
PLISTENV = BUNDLE_ID=com.styluslabs.mapsmac MARKETING_VERSION=$(MARKETING_VERSION) \
  CURRENT_PROJECT_VERSION=$(VERSION_CODE) MINIMUM_OS_VERSION=$(MACOS_MIN)
# app icon (.icns, iconset folder is left in build dir): app/mac/AppIcon.svg (assets/shared/icons/app-icon.svg on
#  macOS style tile) rendered at each size by usvgrender (host tool built by deps/usvg/Makefile), then iconutil
#  makes .icns
MACICON = $(BUILDDIR)/Ascend.icns
MACICON_SVG = app/mac/AppIcon.svg
MACICON_DEPS = $(MACICON_SVG) assets/shared/icons/app-icon.svg
USVGRENDER_DIR = $(abspath $(BUILDDIR))/usvgrender
USVGRENDER = $(USVGRENDER_DIR)/usvgrender
DISTRES = \
  assets/config.default.yaml \
  assets/mapsources.default.yaml \
  assets/plugins \
  assets/res \
  assets/scenes \
  assets/shared \
  $(MACICON)

# usvg's Makefile tracks the tool's dependencies; order-only, so icon is only rendered again when SVGs change
.PHONY: usvgrender
usvgrender:
	$(MAKE) --no-print-directory -C deps/usvg BUILDDIR=$(USVGRENDER_DIR) STB_DIR=../../tangram-es/core/deps/stb

$(MACICON): $(MACICON_DEPS) | usvgrender
	mkdir -p $(BUILDDIR)/Ascend.iconset
	for s in 16 32 128 256 512; do \
	  $(USVGRENDER) --out $(BUILDDIR)/Ascend.iconset/icon_$${s}x$${s}.png --size $$s $(MACICON_SVG) > /dev/null && \
	  $(USVGRENDER) --out $(BUILDDIR)/Ascend.iconset/icon_$${s}x$${s}@2x.png --size $$((s*2)) $(MACICON_SVG) > /dev/null \
	  || exit 1; \
	done
	iconutil -c icns -o $@ $(BUILDDIR)/Ascend.iconset

include deps/ulib/make/mac.mk

else
# Linux
# GLFW
#include tangram-es/platforms/common/module.mk

# Linux platfrom
MODULE_BASE := .

MODULE_SOURCES += \
  tangram-es/platforms/linux/src/linuxPlatform.cpp \
  tangram-es/platforms/common/platform_gl.cpp \
  tangram-es/platforms/common/urlClient.cpp \
  tangram-es/platforms/common/linuxSystemFontHelper.cpp \
  deps/nfd/src/nfd_portal.cpp \
  deps/ugui/platforms/linuxmain.cpp

# UI automation (`ascend --automation <path>`, see app/src/automation.cpp): dev builds only (pass AUTOMATION=0
#  to exclude); never in release packages, and package recipe fails if executable includes it
AUTOMATION ?= 1
ifneq ($(PACKAGE_BUILD),)
  AUTOMATION = 0
endif
ifneq ($(AUTOMATION),0)
  MODULE_SOURCES += app/src/automation.cpp deps/ugui/uidriver.cpp
  # label text in tangram Labels for `labels` dumps (testing/labels)
  DEFS += TANGRAM_LABEL_TEXT
endif
PACKAGE_CHECK = if grep -q "UI automation: reading commands" $(TGT); then echo "error: $(TGT) includes UI automation"; exit 1; fi

MODULE_INC_PUBLIC = tangram-es/platforms/linux/src
MODULE_INC_PRIVATE = app/include tangram-es/platforms/common deps/nfd/src/include deps deps/nanovgXC
MODULE_DEFS_PRIVATE = SVGGUI_NO_SDL

include $(ADD_MODULE)

PKGS = dbus-1 x11

DEFS += TANGRAM_LINUX
# libglvnd's libOpenGL + libGLX if available, else plain libGL (e.g. Alpine: mesa w/o libglvnd)
GL_LIBS := $(shell pkg-config --exists opengl glx && echo -lOpenGL -lGLX || echo -lGL)
LIBS = -pthread $(GL_LIBS) -lXi -lXext -lXcursor -lXrandr -lfontconfig -lcurl -ldl
#CFLAGS = -pthread

PROFILE ?= 0
ifneq ($(PROFILE),0)
  DEFS += TANGRAM_JS_TRACING=1
endif

# distribution package
TGZ_FOLDER = Ascend
TGZ = $(TARGET)-$(GIT_DESCRIBE)-$(GIT_REV).tar.gz
DISTRES = \
  assets/config.default.yaml \
  assets/mapsources.default.yaml \
  assets/plugins \
  assets/res \
  assets/scenes \
  assets/shared \
  app/linux/setup \
  app/linux/INSTALL

# release package: run tests, then build real_tgz in chroot (old glibc for compatibility)
.PHONY: tgz
tgz:
	make -f tests.mk DEBUG=1
	sudo mount --bind $${HOME}/styluslabs $${HOME}/build-chroot$${HOME}/styluslabs/
	sudo mount --rbind $${HOME}/maps $${HOME}/build-chroot$${HOME}/maps/  # rbind: incl. linkfs mount of deps/
	sudo chroot --userspec=$${USER}:$${USER} $${HOME}/build-chroot/ /bin/bash -c "cd $${HOME}/maps/explore && make DEBUG=0 BUILDDIR=build/LinuxRel real_tgz"
	sudo umount -R $${HOME}/build-chroot$${HOME}/maps
	sudo umount $${HOME}/build-chroot$${HOME}/styluslabs

include deps/ulib/make/unix.mk

endif

.DEFAULT_GOAL := all
