TARGET := iphone:clang:latest:15.0
ARCHS := arm64

include $(THEOS)/makefiles/common.mk

TWEAK_NAME = KipasCheat

KipasCheat_FILES = Tweak.xm \
                   src/cheat.cpp \
                   src/il2cpp_api.cpp \
                   src/config_json.mm \
                   src/klog.mm \
                   src/probe.cpp \
                   src/hook.cpp \
                   src/traits.cpp \
                   src/menu.mm

KipasCheat_CFLAGS = -fobjc-arc -std=c++17 -Isrc -O2 -Wno-unused-parameter -Wno-deprecated-declarations \
                    -Wno-error -fno-omit-frame-pointer
KipasCheat_FRAMEWORKS = UIKit Foundation QuartzCore
KipasCheat_INSTALL_PATH = /Library/MobileSubstrate/DynamicLibraries

# Theos >= 2.x no longer ships ldid, and a fresh runner has none — the link step dies with
# "ldid: command not found" before it produces anything. An empty TARGET_CODESIGN makes theos
# link straight to the output instead of shelling out to a signer (see theos/instance/rules.mk:
# `ifneq ($(TARGET_CODESIGN),)`). The dylib is unsigned; KSign, Sideloadly and AltStore all
# re-sign the whole bundle at install time, so nothing downstream cares.
TARGET_CODESIGN :=

include $(THEOS_MAKE_PATH)/tweak.mk
