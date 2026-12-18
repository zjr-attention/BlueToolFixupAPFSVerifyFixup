#include "../APFSVerifyKCSymbol.hpp"
#include "../APFSVerifyHookPolicy.hpp"
#include "../APFSVerifyCompat.hpp"
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>

struct Image { std::uint64_t base; std::vector<std::uint8_t> bytes; };
static const std::uint8_t *readImage(void *ctx, std::uint64_t address, std::uint64_t length) {
    auto &im = *static_cast<Image *>(ctx);
    if (address < im.base || length > im.bytes.size()) return nullptr;
    const std::uint64_t offset = address - im.base;
    if (offset > im.bytes.size() || length > im.bytes.size() - static_cast<std::size_t>(offset)) return nullptr;
    return im.bytes.data() + offset;
}
static void w32(Image &im, std::size_t o, std::uint32_t v) {
    for (unsigned i=0;i<4;i++) im.bytes[o+i]=std::uint8_t(v>>(8*i));
}
static void w64(Image &im, std::size_t o, std::uint64_t v) {
    for (unsigned i=0;i<8;i++) im.bytes[o+i]=std::uint8_t(v>>(8*i));
}
static void segment(Image &im, std::size_t o, const char *name, std::uint64_t vm,
                    std::uint64_t vmsize, std::uint64_t fileoff, std::uint32_t initprot) {
    w32(im,o,0x19); w32(im,o+4,72); std::memcpy(im.bytes.data()+o+8,name,std::strlen(name));
    w64(im,o+24,vm); w64(im,o+32,vmsize); w64(im,o+40,fileoff); w32(im,o+60,initprot);
}
static Image makeImage() {
    Image im{0x10000000, std::vector<std::uint8_t>(0x6000)};
    // MH_FILESET at image base: one KC segment and one APFS fileset entry.
    w32(im,0,0xfeedfacf); w32(im,12,0x0c); w32(im,16,2); w32(im,20,131);
    segment(im,32,"__TEXT",im.base,im.bytes.size(),0,5);
    const std::size_t e=104; const char id[]="com.apple.filesystems.apfs";
    w32(im,e,0x80000035); w32(im,e+4,32+sizeof(id)); w64(im,e+8,im.base+0x1000);
    w64(im,e+16,0x1000); w32(im,e+24,32); std::memcpy(im.bytes.data()+e+32,id,sizeof(id));
    // APFS MH_KEXT_BUNDLE header and load commands.
    const std::size_t k=0x1000; w32(im,k,0xfeedfacf); w32(im,k+12,0x0b); w32(im,k+16,3); w32(im,k+20,168);
    segment(im,k+32,"__TEXT",im.base+0x1000,0x1000,0,5);
    segment(im,k+104,"__LINKEDIT",im.base+0x4000,0x1000,0x4000,1);
    w32(im,k+176,0x02); w32(im,k+180,24); w32(im,k+184,0x4000); w32(im,k+188,1);
    w32(im,k+192,0x4010); w32(im,k+196,19);
    // One external section symbol, _apfs_vnop_verify.
    w32(im,0x4000,1); im.bytes[0x4004]=0x0f; w64(im,0x4008,im.base+0x1500);
    const char strings[]="\0_apfs_vnop_verify\0";
    std::memcpy(im.bytes.data()+0x4010,strings,sizeof(strings));
    return im;
}
static void testResolver() {
    auto im=makeImage(); std::uint64_t value=0;
    auto r=APFSVerify::findKCSymbol(&im,readImage,im.base,"com.apple.filesystems.apfs","_apfs_vnop_verify",value);
    assert(r==APFSVerify::KCSymbolResult::Found && value==im.base+0x1500);
    r=APFSVerify::findKCSymbol(&im,readImage,im.base,"com.apple.filesystems.nope","_apfs_vnop_verify",value);
    assert(r==APFSVerify::KCSymbolResult::MissingFilesetEntry);
    im.bytes[0]=0; r=APFSVerify::findKCSymbol(&im,readImage,im.base,"com.apple.filesystems.apfs","_apfs_vnop_verify",value);
    assert(r==APFSVerify::KCSymbolResult::InvalidHeader);
}
static void testRoutePolicy() {
    using namespace APFSVerify;
    assert(decideApfsVerifyRoute(ExistingRoute::None,SymbolAvailability::EarlyAddressOnly)==RouteDecision::RouteByEarlyAddress);
    assert(decideApfsVerifyRoute(ExistingRoute::Medium,SymbolAvailability::EarlyAddressOnly)==RouteDecision::RouteByEarlyAddress);
    assert(decideApfsVerifyRoute(ExistingRoute::Medium,SymbolAvailability::SymbolsRetained)==RouteDecision::RouteBySymbolWithLongMultiRoute);
    assert(decideApfsVerifyRoute(ExistingRoute::Long,SymbolAvailability::EarlyAddressOnly)==RouteDecision::RouteByEarlyAddress);
    assert(decideApfsVerifyRoute(ExistingRoute::Short,SymbolAvailability::SymbolsRetained)==RouteDecision::RefuseShortRoute);
    assert(decideApfsVerifyRoute(ExistingRoute::Unknown,SymbolAvailability::SymbolsRetained)==RouteDecision::RefuseUnknownRoute);
    assert(!isRouteChainable(ExistingRoute::Short));
    assert(!isRouteChainable(ExistingRoute::Unknown));
    assert(isRouteChainable(ExistingRoute::None));
    assert(isRouteChainable(ExistingRoute::Medium));
    assert(isRouteChainable(ExistingRoute::Long));
    const std::uint8_t shortJump[6]={0xe9,0,0,0,0,0};
    const std::uint8_t longJump[6]={0xff,0x25,0,0,0,0};
    assert(classifyLiluRoute(shortJump,6)==ExistingRoute::Short);
    assert(classifyLiluRoute(longJump,6)==ExistingRoute::Long);
    const std::uint8_t slottedJump[6]={0xff,0x25,0x20,0,0,0};
    assert(classifyLiluRoute(slottedJump,6)==ExistingRoute::Medium);
    const std::uint8_t foreignJump[6]={0x48,0xb8,0,0,0,0};
    assert(classifyLiluRoute(foreignJump,6)==ExistingRoute::Unknown);
    assert(classifyLiluRoute(nullptr,6)==ExistingRoute::Unknown);

    // Entry-prologue reads must remain fully inside the mapped image span.
    assert(containsImageRange(0x1000, 0x2000, 0x1000, 17));
    assert(containsImageRange(0x1000, 0x2000, 0x2fef, 17));
    assert(!containsImageRange(0x1000, 0x2000, 0x2ff0, 17));
    assert(!containsImageRange(0x1000, 0x2000, 0x0fff, 17));
    assert(!containsImageRange(0x1000, 16, 0x1000, 17));
    assert(!containsImageRange(0, 0x2000, 0x1000, 17));

    // Clean Sequoia entries begin with the standard frame-pointer setup. The
    // following register saves and stack allocation may vary across builds.
    const std::uint8_t csOriginal[17] = {
        0x55,0x48,0x89,0xe5,0x41,0x57,0x41,0x56,0x53,0x48,0x83,0xec,0x18,
        0x4c,0x89,0xcb,0x4d
    };
    const std::uint8_t apfsOriginal[17] = {
        0x55,0x48,0x89,0xe5,0x41,0x57,0x41,0x56,0x41,0x55,0x41,0x54,
        0x53,0x48,0x83,0xec,0x68
    };
    const std::uint8_t otherPointRelease[17] = {
        0x55,0x48,0x89,0xe5,0x41,0x55,0x41,0x56,0x53,0x48,0x83,0xec,0x30,
        0x48,0x8b,0x45,0x10
    };
    assert(classifySupportedEntry(csOriginal, sizeof(csOriginal)) == ExistingRoute::None);
    assert(classifySupportedEntry(apfsOriginal, sizeof(apfsOriginal)) == ExistingRoute::None);
    assert(classifySupportedEntry(otherPointRelease, sizeof(otherPointRelease)) == ExistingRoute::None);
    assert(classifySupportedEntry(shortJump, sizeof(shortJump)) == ExistingRoute::Short);
    assert(classifySupportedEntry(longJump, sizeof(longJump)) == ExistingRoute::Long);
    assert(classifySupportedEntry(slottedJump, sizeof(slottedJump)) == ExistingRoute::Medium);
    assert(classifySupportedEntry(foreignJump, sizeof(foreignJump)) == ExistingRoute::Unknown);
    assert(classifySupportedEntry(nullptr, 17) == ExistingRoute::Unknown);

    // Sonoma→Tahoe are supported as major releases; adjacent Darwin majors stay closed.
    assert(apfsVerifyAllowedOnKernel(23));
    assert(apfsVerifyAllowedOnKernel(24));
    assert(apfsVerifyAllowedOnKernel(25));
    assert(!apfsVerifyAllowedOnKernel(22));
    assert(!apfsVerifyAllowedOnKernel(26));
    assert(withinSupportedKernelRange(23));
    assert(withinSupportedKernelRange(24));
    assert(withinSupportedKernelRange(25));
    assert(!withinSupportedKernelRange(22));
    assert(!withinSupportedKernelRange(26));
}
int main(){ testResolver(); testRoutePolicy(); std::puts("APFSVerifyKCSymbol: all tests passed"); }
