#!/usr/bin/env python3
import plistlib
import sys

with open(sys.argv[1], "rb") as stream:
    plist = plistlib.load(stream)

personality = plist["IOKitPersonalities"]["com.bluetoolfixup.apfsverifyfixup"]
assert personality["IOProviderClass"] == "IOResources"
assert personality["IOResourceMatch"] == "IOKit"
assert personality["IOMatchCategory"] == "$(PRODUCT_NAME)"
assert "IOClassCategory" not in personality
assert plist["OSBundleRequired"] == "Root"
assert plist["CFBundleIdentifier"] == "$(PRODUCT_BUNDLE_IDENTIFIER)"
assert plist["OSBundleLibraries"]["as.vit9696.Lilu"] == "1.7.3"

# 版本兼容声明必须与 BlueToolFixup 2.7.2 保持一致:
# ADDPR(config) 的 minKernel/maxKernel 为 Monterey(21)→Tahoe(25)。
# 此处静态校验 Sources/kern_start.cpp 的声明未被改回单版本。
with open(sys.argv[2], "r", encoding="utf-8") as source:
    text = source.read()
assert "KernelVersion::Monterey," in text, "minKernel must stay KernelVersion::Monterey (BlueToolFixup parity)"
assert "KernelVersion::Tahoe," in text, "maxKernel must stay KernelVersion::Tahoe (BlueToolFixup parity)"
assert "-apfsverifybeta" in text, "beta boot-arg parity with BlueToolFixup -btlfxbeta is required"
print("BlueToolFixupAPFSVerifyFixup KEXT metadata: all tests passed")
