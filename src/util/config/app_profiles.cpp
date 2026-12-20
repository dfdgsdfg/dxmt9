#include "app_profiles.hpp"

#include "util_string.hpp"

#include <array>
#include <cstddef>
#include <cstring>
#include <string>

namespace dxmt9::util {
namespace {

constexpr std::uint8_t kFloatStrict = static_cast<std::uint8_t>(FloatEmulationMode::Strict);

// --- Per-profile Tier 4 appliers ---

void applyGtaSa(RuntimeConfig& c) noexcept {
  c.maxFrameRate = 60u;
  c.maxAvailableMemoryMiB = 1024u;
}
void applyGtaIv(RuntimeConfig& c) noexcept {
  c.hideNvidiaGpu = true;
  c.supportDFFormats = false;
  c.deviceLossOnFocusLoss = true;
}

void applyDeferSurface(RuntimeConfig& c) noexcept {
  c.deferSurfaceCreation = true;
}
void applyLenientClear(RuntimeConfig& c) noexcept {
  c.lenientClear = true;
}
void applyStrictFloat(RuntimeConfig& c) noexcept {
  c.floatEmulation = kFloatStrict;
}
void applyStrictFloatCap60(RuntimeConfig& c) noexcept {
  c.floatEmulation = kFloatStrict;
  c.maxFrameRate = 60u;
}
void applyCap60(RuntimeConfig& c) noexcept {
  c.maxFrameRate = 60u;
}
void applyCap240(RuntimeConfig& c) noexcept {
  c.maxFrameRate = 240u;
}
void applyCap300(RuntimeConfig& c) noexcept {
  c.maxFrameRate = 300u;
}
void applyCap360(RuntimeConfig& c) noexcept {
  c.maxFrameRate = 360u;
}
void applyHideNvidia(RuntimeConfig& c) noexcept {
  c.hideNvidiaGpu = true;
}
void applyHideAmd(RuntimeConfig& c) noexcept {
  c.hideAmdGpu = true;
}
void applyDisableDF(RuntimeConfig& c) noexcept {
  c.supportDFFormats = false;
}
void applyBorderlands2(RuntimeConfig& c) noexcept {
  c.lenientClear = true;
  c.supportDFFormats = false;
  c.floatEmulation = kFloatStrict;
}
void applyBorderlandsTps(RuntimeConfig& c) noexcept {
  c.lenientClear = true;
  c.supportDFFormats = false;
}
void applyDeadSpace(RuntimeConfig& c) noexcept {
  c.supportDFFormats = false;
  c.maxFrameRate = 60u;
  c.presentInterval = 1;
}
void applyDeadSpace2(RuntimeConfig& c) noexcept {
  c.maxFrameRate = 60u;
  c.presentInterval = 1;
}
void applyHaloCe(RuntimeConfig& c) noexcept {
  c.customVendorId = 0x1002u;
  c.customDeviceId = 0x4172u;
  c.hasCustomVendorId = true;
  c.hasCustomDeviceId = true;
  c.forceSamplerTypeSpecConstants = true;
}
void applyVampireBloodlines(RuntimeConfig& c) noexcept {
  c.deferSurfaceCreation = true;
  c.memoryTrackTest = true;
  c.maxAvailableMemoryMiB = 1024u;
}
void applyForceAspect16x9(RuntimeConfig& c) noexcept {
  std::memcpy(c.forceAspectRatio, "16:9", 5u);
}
void applyBf2(RuntimeConfig& c) noexcept {
  c.deviceLossOnFocusLoss = true;
  c.countLosableResources = false;
}
void applyNoLosable(RuntimeConfig& c) noexcept {
  c.countLosableResources = false;
}
void applyNoLosableCap60(RuntimeConfig& c) noexcept {
  c.countLosableResources = false;
  c.maxFrameRate = 60u;
}
void applyFocusLoss(RuntimeConfig& c) noexcept {
  c.deviceLossOnFocusLoss = true;
}
void applySplinterCell(RuntimeConfig& c) noexcept {
  c.hideAmdGpu = true;
  c.maxFrameRate = 60u;
  c.deviceLossOnFocusLoss = true;
}
void applyForceSamplerType(RuntimeConfig& c) noexcept {
  c.forceSamplerTypeSpecConstants = true;
}
void applyCachedWriteOnly(RuntimeConfig& c) noexcept {
  c.cachedWriteOnlyBuffers = true;
}
void applyCachedWriteOnlyCap60(RuntimeConfig& c) noexcept {
  c.cachedWriteOnlyBuffers = true;
  c.maxFrameRate = 60u;
}
void applyCachedWriteOnlyNoLosable(RuntimeConfig& c) noexcept {
  c.cachedWriteOnlyBuffers = true;
  c.countLosableResources = false;
}
void applyDeferAndMemTrack(RuntimeConfig& c) noexcept {
  c.deferSurfaceCreation = true;
  c.memoryTrackTest = true;
}
void applyMemTrack(RuntimeConfig& c) noexcept {
  c.memoryTrackTest = true;
}
void applyMemTrack2048(RuntimeConfig& c) noexcept {
  c.maxAvailableMemoryMiB = 2048u;
  c.memoryTrackTest = true;
}
void applyMemTrack1024(RuntimeConfig& c) noexcept {
  c.maxAvailableMemoryMiB = 1024u;
  c.memoryTrackTest = true;
}
void applyMemTrack512(RuntimeConfig& c) noexcept {
  c.maxAvailableMemoryMiB = 512u;
  c.memoryTrackTest = true;
}
void applyGtr(RuntimeConfig& c) noexcept {
  c.maxAvailableMemoryMiB = 1024u;
  c.memoryTrackTest = true;
  c.cachedWriteOnlyBuffers = true;
}
void applyMafia2(RuntimeConfig& c) noexcept {
  c.customVendorId = 0x10deu;
  c.customDeviceId = 0x0402u;
  c.hasCustomVendorId = true;
  c.hasCustomDeviceId = true;
}
void applyCivCityRome(RuntimeConfig& c) noexcept {
  c.customVendorId = 0x10deu;
  c.hasCustomVendorId = true;
}
void applyBea(RuntimeConfig& c) noexcept {
  c.customVendorId = 0x10deu;
  c.customDeviceId = 0x0330u;
  c.hasCustomVendorId = true;
  c.hasCustomDeviceId = true;
  constexpr char kDesc[] = "NVIDIA GeForce FX 5900 Ultra";
  std::memcpy(c.customDeviceDesc, kDesc, sizeof(kDesc));
}
void applySims3(RuntimeConfig& c) noexcept {
  c.customVendorId = 0x10deu;
  c.customDeviceId = 0x1080u;
  c.hasCustomVendorId = true;
  c.hasCustomDeviceId = true;
  constexpr char kDesc[] = "Geforce GTX 580";
  std::memcpy(c.customDeviceDesc, kDesc, sizeof(kDesc));
}
void applyC4(RuntimeConfig& c) noexcept {
  c.customVendorId = 0x10deu;
  c.customDeviceId = 0x0250u;
  c.hasCustomVendorId = true;
  c.hasCustomDeviceId = true;
  constexpr char kDesc[] = "NVIDIA GeForce4 Ti 4600";
  std::memcpy(c.customDeviceDesc, kDesc, sizeof(kDesc));
}
void applyNoDiscard(RuntimeConfig& c) noexcept {
  c.allowDiscard = false;
}
void applyNoDirectMap(RuntimeConfig& c) noexcept {
  c.allowDirectBufferMapping = false;
}
void applyModeCountCompat(RuntimeConfig& c) noexcept {
  c.modeCountCompatibility = true;
}
void applyExtraFrontbuffer(RuntimeConfig& c) noexcept {
  c.extraFrontbuffer = true;
}
void applyLatency1(RuntimeConfig& c) noexcept {
  c.maxFrameLatency = 1u;
}
void applyShaderModel1(RuntimeConfig& c) noexcept {
  c.shaderModel = 1u;
}
void applyTexMem0(RuntimeConfig& c) noexcept {
  c.textureMemoryMiB = 0;
  c.maxAvailableMemoryMiB = 64u;
}
void applyTexMem16(RuntimeConfig& c) noexcept {
  c.textureMemoryMiB = 16;
  c.maxAvailableMemoryMiB = 64u;
}

// --- Static exe basename lists (all lowercase) ---

#define DXMT9_EXES(name, ...) constexpr const char* const name[] = {__VA_ARGS__}
#define DXMT9_ENTRY(slug, exes, parent, app1, app2, fn)                            \
  AppProfileEntry {                                                                \
    slug, exes, static_cast<std::uint8_t>(std::size(exes)), parent, app1, app2, fn \
  }

DXMT9_EXES(kGtaSa, "gta_sa.exe", "gta-sa.exe", "bully.exe");
DXMT9_EXES(kGtaIv, "gtaiv.exe", "playgtaiv.exe", "launchgtaiv.exe", "eflc.exe");
DXMT9_EXES(kCsgo, "csgo.exe");

DXMT9_EXES(kNioh, "nioh.exe");
DXMT9_EXES(kAtelier, "atelier_ayesha.exe", "atelier_ayesha_en.exe", "atelier_escha_and_logy.exe",
           "atelier_escha_and_logy_en.exe", "atelier_shallie.exe", "atelier_shallie_en.exe",
           "a18.exe", "a11r_x64_release.exe", "a11r_x64_release_en.exe", "a12v_x64_release.exe",
           "a12v_x64_release_en.exe", "a13v_x64_release.exe", "a13v_x64_release_en.exe",
           "atelier_lulua.exe", "atelier_lydie_and_suelle.exe", "atelier_ryza.exe",
           "atelier_ryza_2.exe", "atelier_ryza_3.exe", "atelier_sophie_2.exe",
           "atelier_lydie_and_suelle_dx.exe", "atelier_firis_dx.exe", "atelier_sophie_dx.exe");
DXMT9_EXES(kFairyTail, "fairy_tail.exe");
DXMT9_EXES(kCnn, "cnn.exe");
DXMT9_EXES(kSopffo, "sopffo.exe");
DXMT9_EXES(kSrbt, "srbt.exe");
DXMT9_EXES(kHatInTime, "hatintimegame.exe");
DXMT9_EXES(kAnarchyOnline, "anarchyonline.exe");
DXMT9_EXES(kBorderlands, "borderlands.exe");
DXMT9_EXES(kBorderlands2, "borderlands2.exe");
DXMT9_EXES(kBorderlandsTps, "borderlandspresequel.exe");
DXMT9_EXES(kGothic3, "gothic3.exe", "gothic3final.exe", "gothic iii forsaken gods.exe");
DXMT9_EXES(kSonicAdv2, "launcher.exe", "sonic2app.exe");
DXMT9_EXES(kDeadSpace, "dead space.exe");
DXMT9_EXES(kDeadSpace2, "deadspace2.exe");
DXMT9_EXES(kHaloCe, "halo.exe", "haloce.exe");
DXMT9_EXES(kVampire, "vampire.exe");
DXMT9_EXES(kSkShinovi, "skshinoviversus.exe");
DXMT9_EXES(kSkyrim, "tesv.exe");
DXMT9_EXES(kNeptunia, "neptunia.exe");
DXMT9_EXES(kBf2, "bf2.exe", "bf2142.exe", "prbf2.exe");
DXMT9_EXES(kSpellForce2, "spellforce2.exe", "spellforce2faithindestiny.exe",
           "spellforce2demonofthepast.exe");
DXMT9_EXES(kTombRaider, "trl.exe", "tra.exe", "tru.exe");
DXMT9_EXES(kEverquest, "eqgame.exe");
DXMT9_EXES(kDarkMessiah, "mm.exe");
DXMT9_EXES(kMafia2, "mafia2.exe");
DXMT9_EXES(kWar, "war.exe", "war-64.exe", "wartest.exe", "wartest-64.exe");
DXMT9_EXES(kDragonNest, "dragonnest_x64.exe");
DXMT9_EXES(kDst, "dst.exe");
DXMT9_EXES(kKohan2, "k2.exe");
DXMT9_EXES(kTlpsl, "tlpsl.exe");
DXMT9_EXES(kNinjaGaiden, "ninja gaiden sigma.exe", "ninja gaiden sigma2.exe");
DXMT9_EXES(kDemonstone, "demonstone.exe");
DXMT9_EXES(kFarCry, "farcry.exe");
DXMT9_EXES(kSineMoraEx, "sinemoraex.exe");
DXMT9_EXES(kRo2, "rogame.exe");
DXMT9_EXES(kDarkSouls2, "darksoulsii.exe");
DXMT9_EXES(kDogfight1942, "dogfight1942.exe");
DXMT9_EXES(kBayonetta, "bayonetta.exe");
DXMT9_EXES(kRaymanOrigins, "rayman origins.exe");
DXMT9_EXES(kGuiltyGearXrd, "guiltygearxrd.exe");
DXMT9_EXES(kRbr, "richardburnsrally_sse.exe");
DXMT9_EXES(kBbcf, "bbcf.exe");
DXMT9_EXES(kLimbo, "limbo.exe");
DXMT9_EXES(kBsgLauncher, "bsglauncher.exe");
DXMT9_EXES(kSwtfu2, "swtfu2.exe");
DXMT9_EXES(kEoa, "eoa.exe");
DXMT9_EXES(kSupCom, "supremecommander.exe", "forgedalliance.exe");
DXMT9_EXES(kBionicCommando, "bionic_commando.exe");
DXMT9_EXES(kBge, "bge.exe");
DXMT9_EXES(kKof13, "kofxiii.exe", "kof13_win32_release.exe");
DXMT9_EXES(kYsOrigin, "yso_win.exe");
DXMT9_EXES(kSaintsRow2, "sr2_pc.exe");
DXMT9_EXES(kWitcher, "witcher.exe");
DXMT9_EXES(kGhwt, "ghwt.exe", "ghwt_definitive.exe");
DXMT9_EXES(kTheShip, "ship.exe");
DXMT9_EXES(kSinEpisodes, "sinepisodes.exe");
DXMT9_EXES(kHammer, "hammer.exe", "hammerplusplus.exe", "mallet.exe", "wc.exe");
DXMT9_EXES(kApb, "apb.exe");
DXMT9_EXES(kBattleMages, "mages.exe");
DXMT9_EXES(kPrinceOfPersia, "prince of persia.exe", "princeofpersia_launcher.exe");
DXMT9_EXES(kFear, "fear.exe", "fearmp.exe", "fearxp.exe", "fearxp2.exe");
DXMT9_EXES(kSecretWorld, "secretworldlegends.exe");
DXMT9_EXES(kFarCry2, "farcry2.exe", "farcry2game.exe");
DXMT9_EXES(kDs, "ds.exe");
DXMT9_EXES(kAh3lm, "ah3lm.exe", "aalib.exe");
DXMT9_EXES(kMaxPayne3, "maxpayne3.exe");
DXMT9_EXES(kStarWarsEaw, "starwarsg.exe", "sweaw.exe", "swfoc.exe");
DXMT9_EXES(kCivCityRome, "civcity rome.exe");
DXMT9_EXES(kSh2pc, "sh2pc.exe");
DXMT9_EXES(kLegoIndy, "legoindy.exe");
DXMT9_EXES(kLegoBatman, "legobatman.exe", "game.exe");
DXMT9_EXES(kThumper, "thumper_dx9.exe");
DXMT9_EXES(kRedOrchestra, "redorchestra.exe");
DXMT9_EXES(kBea, "bea.exe");
DXMT9_EXES(kAstebreed, "astebreed.exe");
DXMT9_EXES(kDungeonLords, "dlsteamedition.exe", "dlords.exe");
DXMT9_EXES(kTestDrive2, "testdrive2.exe");
DXMT9_EXES(kPerilousWarp, "game.exe");
DXMT9_EXES(kAn2, "an2.dat");
DXMT9_EXES(kPsiOps, "psiops.exe");
DXMT9_EXES(kAlone, "alone.exe");
DXMT9_EXES(kScarface, "scarface.exe");
DXMT9_EXES(kHeroesAnnihilated, "engine.exe");
DXMT9_EXES(kRrre, "rrre.exe", "rrre64.exe");
DXMT9_EXES(kBlitzkrieg2, "game.exe");
DXMT9_EXES(kBioDungeon, "biodungeon.exe", "biolab2.exe", "minedungeon2.exe");
DXMT9_EXES(kSims3, "ts3.exe", "ts3w.exe");
DXMT9_EXES(kPirates, "pirates!.exe");
DXMT9_EXES(kDukeForever, "dukeforever.exe");
DXMT9_EXES(kAnito, "anito.exe");
DXMT9_EXES(kRt3, "rt3.exe");
DXMT9_EXES(kNfs4, "nfs4.exe");
DXMT9_EXES(kNfshp2, "nfshp2.exe");
DXMT9_EXES(kIgi2, "igi2.exe");
DXMT9_EXES(kScrap, "scrap.exe");
DXMT9_EXES(kVRally3, "vrally3.exe", "vrally3demo.exe");
DXMT9_EXES(kSoldiers, "soldiers.exe");
DXMT9_EXES(kCossacks2, "engine.exe");
DXMT9_EXES(kAlexander, "engine.exe");
DXMT9_EXES(k3dMark2001, "3dmark2001.exe", "3dmark2001se.exe");
DXMT9_EXES(kDfbhd, "dfbhd.exe");
DXMT9_EXES(kX2, "x2.exe");
DXMT9_EXES(kFellowship, "fellowship.exe");
DXMT9_EXES(kInquisitor, "inquisitor.exe");
DXMT9_EXES(kArtOfMurder, "game.exe");
DXMT9_EXES(kMaxPayne, "maxpayne.exe");
DXMT9_EXES(kFifa2003, "fifa2003.exe", "fifa2003demo.exe");
DXMT9_EXES(kSplinterCell2, "splintercell2.exe");
DXMT9_EXES(kChrome, "chromesingle.exe", "chromenet.exe");
DXMT9_EXES(kRayman3, "rayman3.exe");
DXMT9_EXES(kSplinterCell, "splintercell.exe");
DXMT9_EXES(kTrainz, "trainz.exe");
DXMT9_EXES(kAim, "aim.exe");
DXMT9_EXES(kSfc3, "sfc3.exe");
DXMT9_EXES(kGtr, "gtr.exe", "gtrdemo.exe", "3dconfig.exe", "config.exe");
DXMT9_EXES(kC4, "c4.exe", "c4lan.exe");
DXMT9_EXES(kAqua, "aqua.exe");
DXMT9_EXES(kLegoRacers2, "lego racers 2.exe");
DXMT9_EXES(kSmashUpDerby, "cars.exe");

constexpr AppProfileEntry kCatalog[] = {
    // Core dxmt9 legacy profile + DXVK-aligned D3D9 profiles (optional Steam AppIDs)
    DXMT9_ENTRY("gta-sa", kGtaSa, nullptr, 12120u, 12200u, applyGtaSa),
    DXMT9_ENTRY("gta-iv", kGtaIv, nullptr, 12210u, 0u, applyGtaIv),
    DXMT9_ENTRY("csgo", kCsgo, nullptr, 730u, 0u, applyHideNvidia),

    // DXVK D3D9 compatibility catalog (zero-regex, Steam-optional)
    DXMT9_ENTRY("borderlands2", kBorderlands2, nullptr, 49520u, 0u, applyBorderlands2),
    DXMT9_ENTRY("borderlands-tps", kBorderlandsTps, nullptr, 261640u, 0u, applyBorderlandsTps),
    DXMT9_ENTRY("borderlands", kBorderlands, nullptr, 8980u, 0u, applyLenientClear),
    DXMT9_ENTRY("a-hat-in-time", kHatInTime, nullptr, 253230u, 0u, applyLenientClear),
    DXMT9_ENTRY("sonic-adventure-2", kSonicAdv2, "sonic adventure 2", 213610u, 0u,
                applyStrictFloatCap60),
    DXMT9_ENTRY("red-orchestra-2", kRo2, nullptr, 0u, 0u, applyStrictFloat),
    DXMT9_ENTRY("dark-souls-2", kDarkSouls2, nullptr, 236430u, 335300u, applyStrictFloat),
    DXMT9_ENTRY("dogfight-1942", kDogfight1942, nullptr, 0u, 0u, applyStrictFloat),
    DXMT9_ENTRY("bayonetta", kBayonetta, nullptr, 460790u, 0u, applyStrictFloat),
    DXMT9_ENTRY("rayman-origins", kRaymanOrigins, nullptr, 0u, 0u, applyStrictFloat),
    DXMT9_ENTRY("guilty-gear-xrd", kGuiltyGearXrd, nullptr, 0u, 0u, applyStrictFloat),
    DXMT9_ENTRY("richard-burns-rally", kRbr, nullptr, 0u, 0u, applyStrictFloat),
    DXMT9_ENTRY("bbcf", kBbcf, nullptr, 0u, 0u, applyStrictFloat),
    DXMT9_ENTRY("supreme-commander", kSupCom, nullptr, 0u, 0u, applyStrictFloat),
    DXMT9_ENTRY("max-payne-3", kMaxPayne3, nullptr, 204100u, 0u, applyStrictFloat),
    DXMT9_ENTRY("thumper", kThumper, nullptr, 0u, 0u, applyStrictFloat),
    DXMT9_ENTRY("gothic-3", kGothic3, nullptr, 0u, 0u, applyDisableDF),
    DXMT9_ENTRY("dead-space", kDeadSpace, nullptr, 17470u, 0u, applyDeadSpace),
    DXMT9_ENTRY("dead-space-2", kDeadSpace2, nullptr, 47780u, 0u, applyDeadSpace2),
    DXMT9_ENTRY("halo-ce", kHaloCe, nullptr, 0u, 0u, applyHaloCe),
    DXMT9_ENTRY("skyrim", kSkyrim, nullptr, 72850u, 0u, applyHideNvidia),
    DXMT9_ENTRY("mafia-2", kMafia2, nullptr, 0u, 0u, applyMafia2),
    DXMT9_ENTRY("warhammer-online", kWar, nullptr, 0u, 0u, applyHideNvidia),
    DXMT9_ENTRY("far-cry", kFarCry, nullptr, 0u, 0u, applyHideAmd),
    DXMT9_ENTRY("civcity-rome", kCivCityRome, nullptr, 0u, 0u, applyCivCityRome),
    DXMT9_ENTRY("bea", kBea, nullptr, 0u, 0u, applyBea),
    DXMT9_ENTRY("sims-3", kSims3, nullptr, 0u, 0u, applySims3),
    DXMT9_ENTRY("rrre", kRrre, nullptr, 0u, 0u, applyHideNvidia),
    DXMT9_ENTRY("c4", kC4, nullptr, 0u, 0u, applyC4),
    DXMT9_ENTRY("perilous-warp", kPerilousWarp, "perilous warp", 0u, 0u, applyHideNvidia),
    DXMT9_ENTRY("battlefield-2", kBf2, nullptr, 0u, 0u, applyBf2),
    DXMT9_ENTRY("red-orchestra", kRedOrchestra, nullptr, 0u, 0u, applyBf2),
    DXMT9_ENTRY("astebreed", kAstebreed, nullptr, 0u, 0u, applyNoLosableCap60),
    DXMT9_ENTRY("pirates", kPirates, nullptr, 0u, 0u, applyNoLosable),
    DXMT9_ENTRY("inquisitor", kInquisitor, nullptr, 0u, 0u, applyNoLosable),
    DXMT9_ENTRY("sfc3", kSfc3, nullptr, 0u, 0u, applyNoLosable),
    DXMT9_ENTRY("eoa", kEoa, nullptr, 0u, 0u, applyCachedWriteOnlyNoLosable),
    DXMT9_ENTRY("bio-dungeon", kBioDungeon, nullptr, 0u, 0u, applyNoLosable),
    DXMT9_ENTRY("test-drive-2", kTestDrive2, nullptr, 0u, 0u, applyFocusLoss),
    DXMT9_ENTRY("splinter-cell", kSplinterCell, nullptr, 0u, 0u, applySplinterCell),
    DXMT9_ENTRY("trainz", kTrainz, nullptr, 0u, 0u, applyFocusLoss),
    DXMT9_ENTRY("aim", kAim, nullptr, 0u, 0u, applyFocusLoss),
    DXMT9_ENTRY("spellforce-2", kSpellForce2, nullptr, 0u, 0u, applyForceSamplerType),
    DXMT9_ENTRY("swtfu2", kSwtfu2, nullptr, 0u, 0u, applyForceSamplerType),
    DXMT9_ENTRY("nioh", kNioh, nullptr, 0u, 0u, applyDeferSurface),
    DXMT9_ENTRY("atelier", kAtelier, nullptr, 0u, 0u, applyDeferSurface),
    DXMT9_ENTRY("fairy-tail", kFairyTail, nullptr, 0u, 0u, applyDeferSurface),
    DXMT9_ENTRY("cnn", kCnn, nullptr, 0u, 0u, applyDeferSurface),
    DXMT9_ENTRY("sopffo", kSopffo, nullptr, 0u, 0u, applyDeferSurface),
    DXMT9_ENTRY("srbt", kSrbt, nullptr, 0u, 0u, applyDeferSurface),
    DXMT9_ENTRY("vampire-bloodlines", kVampire, nullptr, 2600u, 0u, applyVampireBloodlines),
    DXMT9_ENTRY("dark-messiah", kDarkMessiah, nullptr, 0u, 0u, applyDeferAndMemTrack),
    DXMT9_ENTRY("dst", kDst, nullptr, 0u, 0u, applyDeferSurface),
    DXMT9_ENTRY("tlpsl", kTlpsl, nullptr, 0u, 0u, applyDeferSurface),
    DXMT9_ENTRY("ninja-gaiden-sigma", kNinjaGaiden, nullptr, 0u, 0u, applyDeferSurface),
    DXMT9_ENTRY("scrap", kScrap, nullptr, 0u, 0u, applyDeferSurface),
    DXMT9_ENTRY("scarface", kScarface, nullptr, 0u, 0u, applyNoDiscard),
    DXMT9_ENTRY("3dmark2001", k3dMark2001, nullptr, 0u, 0u, applyNoDirectMap),
    DXMT9_ENTRY("max-payne", kMaxPayne, nullptr, 0u, 0u, applyNoDirectMap),
    DXMT9_ENTRY("lego-racers-2", kLegoRacers2, nullptr, 0u, 0u, applyNoDirectMap),
    DXMT9_ENTRY("smash-up-derby", kSmashUpDerby, "smash up derby", 0u, 0u, applyNoDirectMap),
    DXMT9_ENTRY("aqua", kAqua, nullptr, 0u, 0u, applyModeCountCompat),
    DXMT9_ENTRY("an2", kAn2, nullptr, 0u, 0u, applyModeCountCompat),
    DXMT9_ENTRY("silent-hill-2", kSh2pc, nullptr, 0u, 0u, applyExtraFrontbuffer),
    DXMT9_ENTRY("ys-origin", kYsOrigin, nullptr, 0u, 0u, applyLatency1),
    DXMT9_ENTRY("bsg-launcher", kBsgLauncher, nullptr, 0u, 0u, applyShaderModel1),
    DXMT9_ENTRY("sk-shinovi-versus", kSkShinovi, nullptr, 0u, 0u, applyForceAspect16x9),
    DXMT9_ENTRY("neptunia", kNeptunia, nullptr, 0u, 0u, applyForceAspect16x9),
    DXMT9_ENTRY("tomb-raider", kTombRaider, nullptr, 0u, 0u, applyCachedWriteOnlyCap60),
    DXMT9_ENTRY("everquest", kEverquest, nullptr, 0u, 0u, applyCachedWriteOnly),
    DXMT9_ENTRY("hammer", kHammer, nullptr, 0u, 0u, applyCachedWriteOnly),
    DXMT9_ENTRY("apb", kApb, nullptr, 0u, 0u, applyCachedWriteOnly),
    DXMT9_ENTRY("battle-mages", kBattleMages, "battle mages", 0u, 0u, applyCachedWriteOnly),
    DXMT9_ENTRY("far-cry-2", kFarCry2, nullptr, 0u, 0u, applyCachedWriteOnly),
    DXMT9_ENTRY("lego-indy", kLegoIndy, nullptr, 0u, 0u, applyCachedWriteOnly),
    DXMT9_ENTRY("lego-batman", kLegoBatman, "legobatman", 0u, 0u, applyCachedWriteOnly),
    DXMT9_ENTRY("nfshp2", kNfshp2, nullptr, 0u, 0u, applyCachedWriteOnly),
    DXMT9_ENTRY("dfbhd", kDfbhd, nullptr, 0u, 0u, applyCachedWriteOnly),
    DXMT9_ENTRY("x2", kX2, nullptr, 0u, 0u, applyCachedWriteOnly),
    DXMT9_ENTRY("art-of-murder", kArtOfMurder, "art of murder", 0u, 0u, applyCachedWriteOnly),
    DXMT9_ENTRY("fifa2003", kFifa2003, nullptr, 0u, 0u, applyCachedWriteOnly),
    DXMT9_ENTRY("saints-row-2", kSaintsRow2, nullptr, 0u, 0u, applyTexMem0),
    DXMT9_ENTRY("ghwt", kGhwt, nullptr, 0u, 0u, applyTexMem16),
    DXMT9_ENTRY("ds", kDs, nullptr, 0u, 0u, applyTexMem0),
    DXMT9_ENTRY("dungeon-lords", kDungeonLords, nullptr, 0u, 0u, applyTexMem0),
    DXMT9_ENTRY("anarchy-online", kAnarchyOnline, nullptr, 0u, 0u, applyMemTrack),
    DXMT9_ENTRY("dragon-nest", kDragonNest, nullptr, 0u, 0u, applyMemTrack),
    DXMT9_ENTRY("kohan-2", kKohan2, nullptr, 0u, 0u, applyMemTrack),
    DXMT9_ENTRY("the-ship", kTheShip, nullptr, 0u, 0u, applyMemTrack),
    DXMT9_ENTRY("sin-episodes", kSinEpisodes, nullptr, 0u, 0u, applyMemTrack),
    DXMT9_ENTRY("secret-world-legends", kSecretWorld, nullptr, 0u, 0u, applyMemTrack),
    DXMT9_ENTRY("star-wars-eaw", kStarWarsEaw, nullptr, 0u, 0u, applyMemTrack2048),
    DXMT9_ENTRY("alone", kAlone, nullptr, 0u, 0u, applyMemTrack),
    DXMT9_ENTRY("blitzkrieg-2", kBlitzkrieg2, "blitzkrieg 2", 0u, 0u, applyMemTrack),
    DXMT9_ENTRY("anito", kAnito, nullptr, 0u, 0u, applyMemTrack1024),
    DXMT9_ENTRY("nfs4", kNfs4, nullptr, 0u, 0u, applyMemTrack1024),
    DXMT9_ENTRY("soldiers", kSoldiers, nullptr, 0u, 0u, applyMemTrack512),
    DXMT9_ENTRY("gtr", kGtr, "gtr", 0u, 0u, applyGtr),
    DXMT9_ENTRY("limbo", kLimbo, nullptr, 0u, 0u, applyCap60),
    DXMT9_ENTRY("bionic-commando", kBionicCommando, nullptr, 0u, 0u, applyCap60),
    DXMT9_ENTRY("beyond-good-and-evil", kBge, nullptr, 0u, 0u, applyCap60),
    DXMT9_ENTRY("kof-xiii", kKof13, nullptr, 0u, 0u, applyCap60),
    DXMT9_ENTRY("witcher", kWitcher, nullptr, 0u, 0u, applyCap300),
    DXMT9_ENTRY("prince-of-persia", kPrinceOfPersia, nullptr, 0u, 0u, applyCap240),
    DXMT9_ENTRY("fear", kFear, nullptr, 0u, 0u, applyCap360),
    DXMT9_ENTRY("ah3lm", kAh3lm, nullptr, 0u, 0u, applyCap60),
    DXMT9_ENTRY("psi-ops", kPsiOps, nullptr, 0u, 0u, applyCap60),
    DXMT9_ENTRY("duke-forever", kDukeForever, nullptr, 0u, 0u, applyCap60),
    DXMT9_ENTRY("rt3", kRt3, nullptr, 0u, 0u, applyCap60),
    DXMT9_ENTRY("igi2", kIgi2, nullptr, 0u, 0u, applyCap60),
    DXMT9_ENTRY("vrally3", kVRally3, nullptr, 0u, 0u, applyCap60),
    DXMT9_ENTRY("fellowship", kFellowship, nullptr, 0u, 0u, applyCap60),
    DXMT9_ENTRY("splinter-cell-2", kSplinterCell2, nullptr, 0u, 0u, applyCap60),
    DXMT9_ENTRY("chrome", kChrome, nullptr, 0u, 0u, applyCap60),
    DXMT9_ENTRY("rayman-3", kRayman3, nullptr, 0u, 0u, applyCap60),
    DXMT9_ENTRY("demonstone", kDemonstone, nullptr, 0u, 0u, applyCap60),
    DXMT9_ENTRY("sinemora-ex", kSineMoraEx, nullptr, 0u, 0u, applyCap60),
    DXMT9_ENTRY("heroes-annihilated", kHeroesAnnihilated, "heroes of annihilated empires", 0u, 0u,
                applyCap60),
    DXMT9_ENTRY("cossacks-2", kCossacks2, "cossacks ii", 0u, 0u, applyCap60),
    DXMT9_ENTRY("alexander", kAlexander, "alexander", 0u, 0u, applyCap60),
};

#undef DXMT9_ENTRY
#undef DXMT9_EXES

std::string_view canonicalizeAlias(std::string_view lower) noexcept {
  if (lower == "gta_sa" || lower == "gtasa") return "gta-sa";
  if (lower == "gta_iv" || lower == "gta4" || lower == "gtaiv") return "gta-iv";
  if (lower == "cs-go") return "csgo";
  if (lower == "bf2") return "battlefield-2";
  if (lower == "bl2") return "borderlands2";
  return lower;
}

}  // namespace

const AppProfileEntry* findAppProfileById(std::string_view name) noexcept {
  const std::string lower = str::toLowerAscii(std::string(name));
  const std::string_view canonical = canonicalizeAlias(lower);
  for (const auto& entry : kCatalog) {
    if (canonical == entry.id) {
      return &entry;
    }
  }
  return nullptr;
}

const AppProfileEntry* findAppProfileBySteamAppId(std::uint32_t appId) noexcept {
  if (appId == 0u) {
    return nullptr;
  }
  for (const auto& entry : kCatalog) {
    if (entry.steamAppId == appId || (entry.steamAppIdAlt != 0u && entry.steamAppIdAlt == appId)) {
      return &entry;
    }
  }
  return nullptr;
}

const AppProfileEntry* findAppProfileByExe(std::string_view exeLower,
                                           std::string_view parentDirLower) noexcept {
  if (exeLower.empty()) {
    return nullptr;
  }
  for (const auto& entry : kCatalog) {
    if (entry.parentDirContains != nullptr &&
        parentDirLower.find(entry.parentDirContains) == std::string_view::npos) {
      continue;
    }
    for (std::uint8_t i = 0u; i < entry.exeCount; ++i) {
      if (exeLower == entry.exeNames[i]) {
        return &entry;
      }
    }
  }
  return nullptr;
}

std::size_t appProfileCatalogCount() noexcept {
  return std::size(kCatalog);
}

}  // namespace dxmt9::util
