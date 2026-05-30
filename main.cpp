// ============================================================================
// canvas-energy-demo. A minimal Canvas mod for Sky: Children of the Light.
//
// It does exactly ONE thing: read and change your skykid's energy.  No
// backend/frontend split, no AppContext, no threads. Everything lives in this
// one file so it reads top to bottom as a learning template.
//
// HOW A CANVAS MOD WORKS (the contract):
//   * Canvas loads this .so and reads the embedded `.config` section
//     (config.json), stapled on at build time by objcopy.
//   * Canvas calls our exported  InitLate()  once, after the game library is
//   up.
//     That's where we resolve game functions by pattern scan.
//   * Canvas calls our exported  Start()  to get a pointer to our per-frame UI
//     function (Menu).  Canvas drives ImGui itself (NewFrame/Render) and calls
//     Menu() every frame INSIDE an already open ImGui window, so we just emit
//     widgets, no Begin()/End() of our own.
//
// HOW WE REACH ENERGY (the pointer chain, all offsets are for Sky 0.33.5):
//   Game*  (handed to us each frame by hooking the engine's per-frame function)
//     + 0x310  -> AvatarBarn*
//     findLocalAvatar(barn, 1) -> Avatar*        (an engine function we call)
//     + 0x28   -> Energy sub-struct*
//        + 0x2c -> current energy (live)   float, XOR-obfuscated (see below)
//        + 0x30 -> energy snapshot         float, XOR-obfuscated
//        + 0x44 -> previous-frame energy   plain float
//        + 0x84 -> energy cap              plain float
//   THE XOR TRICK: live/snapshot floats are stored xored with the low 32 bits
//   of THEIR OWN ADDRESS (key = (uint32_t)&field).  Sky does this so a plain
//   memory scan for "100.0" finds nothing.  To read: float = rawU32 ^ addr.
//   To write: rawU32 = floatBits ^ addr.  Keep live/snapshot/prev in sync so
//   the engine's next tick doesn't restore the old value from the snapshot.
//
// Offsets and patterns drift between game versions; if Sky updates, these are
// what you'd re-find.  Everything else is generic.
// ============================================================================

#include "includes/cipher/Cipher.h"      // CipherHook (install our frame hook)
#include "includes/cipher/CipherUtils.h" // CipherScanPattern
#include "includes/imgui/imgui.h"        // UI (symbols provided by the host)

#include <android/log.h>
#include <cstdint>
#include <cstring>

// --- tiny logcat helper -----------------------------------------------------
#define LOG_TAG "energy-demo"
#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, LOG_TAG, __VA_ARGS__)
#define LOGE(...) __android_log_print(ANDROID_LOG_ERROR, LOG_TAG, __VA_ARGS__)

// Canvas entry-point function-pointer type: Start() returns one of these.
using func = void (*)();

namespace {

// ---------------------------------------------------------------------------
// Offsets (Sky 0.33.5).  uintptr_t-typed so pointer arithmetic stays in bytes.
// ---------------------------------------------------------------------------
constexpr std::uintptr_t OFF_GAME_BOOT_STATE =
    0x1694; // int32; >= 2 == in world
constexpr std::uintptr_t OFF_GAME_AVATAR_BARN = 0x310; // Game -> AvatarBarn*
constexpr std::uintptr_t OFF_AVATAR_ENERGY = 0x28; // Avatar -> energy struct*
constexpr std::uintptr_t OFF_ENERGY_LIVE = 0x2c;   // current energy (XOR'd)
constexpr std::uintptr_t OFF_ENERGY_SNAP = 0x30;   // snapshot (XOR'd)
constexpr std::uintptr_t OFF_ENERGY_PREV = 0x44;   // prev frame (plain)
constexpr std::uintptr_t OFF_ENERGY_CAP = 0x84;    // cap (plain float)

// Decode/encode the address-keyed XOR floats (see the header comment).  The key
// is the low 32 bits of the field's own absolute address.
float DecodeXorFloat(std::uintptr_t fieldAddr) {
  const std::uint32_t stored =
      *reinterpret_cast<const std::uint32_t *>(fieldAddr);
  const std::uint32_t decoded = stored ^ static_cast<std::uint32_t>(fieldAddr);
  float out;
  std::memcpy(&out, &decoded, sizeof(out));
  return out;
}
void EncodeXorFloat(std::uintptr_t fieldAddr, float value) {
  std::uint32_t bits;
  std::memcpy(&bits, &value, sizeof(bits));
  *reinterpret_cast<std::uint32_t *>(fieldAddr) =
      bits ^ static_cast<std::uint32_t>(fieldAddr);
}

// ---------------------------------------------------------------------------
// Engine function we CALL: walks the avatar barn and returns the local
// player's Avatar*.  Signature is (avatarBarn*, filter); filter=1 == local.
// We find its address by scanning for its first 32 instruction bytes.
// ---------------------------------------------------------------------------
using FindLocalAvatar_t = std::uintptr_t (*)(std::uintptr_t barn, int filter);
// "Slot walker": 1 match across Sky 0.32.6-0.33.5.  Some 16-bit immediates in
// the prologue encode slot-layout offsets that drift between versions, so the
// drifting bytes are wildcarded (??) to keep the single pattern matching.
constexpr const char *PATTERN_FIND_LOCAL_AVATAR =
    "FD 7B BF A9 FD 03 00 91 ?? ?? 81 52 ?? ?? 81 52 ?? 07 80 52 ?? 00 A0 72 "
    "?? ?? 97 52 ?? 00 A0 72 ?? 68 6A 38 ?? 00 00 35 ?? 05 00 F1 00 00 0B 8B "
    "?? FF FF 54 E0 03 1F AA ?? ?? ?? A8 C0 03 5F D6 ?? 00 00 36 ?? 68 68 78 "
    "?? 00 18 37";

// ---------------------------------------------------------------------------
// Engine function we HOOK: the per-frame "GameFrame" tick.  Its first argument
// (x0) is the Game*, the root of every pointer chain, so hooking it is how a
// mod gets a live Game pointer.  We scan for a byte sequence in the middle of
// the function (its "body"), then walk backwards to the real function start
// (the stp x29,x30 prologue) because a hook must be installed at the entry.
// ---------------------------------------------------------------------------
using GameFrame_t = void (*)(std::uintptr_t game);
constexpr const char *PATTERN_GAME_FRAME_BODY =
    "60 BE 40 F9 61 ?? 44 F9 62 12 40 F9 ?? ?? ?? 94 00 E4 00 6F 80 02 00 AD "
    "C8 ?? 5B 39 ?? ?? ?? 34 B5 00 00 35 68 E6 40 F9 22 00 80 52 01 01 42 A9 "
    "?? ?? ?? 94 "
    "DF ?? 1B 39 C1 ?? 1A 91 E0 03 13 AA ?? ?? ?? ?? E0 03 13 AA ?? ?? ?? ?? "
    "E0 03 13 AA ?? ?? ?? ?? ?? ?? ?? 94 ?? ?? ?? 94 ?? ?? ?? 94 "
    "68 ?? 58 B9 ?? ?? 5B 39 08 05 00 11 68 ?? 18 B9";
constexpr std::uintptr_t MAX_GAME_FRAME_BACKSCAN = 0xe0;

// ---------------------------------------------------------------------------
// Runtime state (plain file scope. This is a demo, not a framework).
// ---------------------------------------------------------------------------
std::uintptr_t g_game = 0; // captured fresh every frame
FindLocalAvatar_t g_findLocalAvatar = nullptr;
GameFrame_t g_gameFrameOrig = nullptr; // original, called from our hook
bool g_alwaysFull = false;             // hold energy at cap every frame

// How many times our GameFrame hook has actually run.  Written on the game
// thread, read on the UI thread. A torn read of an int is harmless for a
// diagnostic counter, so no atomic here.  If this stays 0 in a world, our hook
// isn't firing because another mod owns the frame hook (Canvas chains hooks,
// but the chain doesn't always reach us).  That's the ONE failure this template
// surfaces. See the README caveat: disable other mods first.
unsigned g_frameCount = 0;

// Set if a startup pattern scan fails.  Shown in Menu() instead of the energy
// UI.  In practice this only happens when Sky updates and an offset/pattern
// drifts (a conflicting mod does NOT cause this; its hook leaves our scan
// bytes intact, which shows up as g_frameCount staying 0 instead).
const char *g_scanError = nullptr;

// Walk the chain Game -> AvatarBarn -> Avatar -> energy struct.  Returns 0 if
// any link is null or we're not in the world yet (menus, loading screens).
std::uintptr_t ResolveEnergyStruct(std::uintptr_t game) {
  if (!game || g_findLocalAvatar == nullptr)
    return 0;
  if (*reinterpret_cast<const std::int32_t *>(game + OFF_GAME_BOOT_STATE) < 2)
    return 0; // not in world
  const auto barn =
      *reinterpret_cast<const std::uintptr_t *>(game + OFF_GAME_AVATAR_BARN);
  if (!barn)
    return 0;
  const std::uintptr_t avatar = g_findLocalAvatar(barn, 1);
  if (!avatar)
    return 0;
  return *reinterpret_cast<const std::uintptr_t *>(avatar + OFF_AVATAR_ENERGY);
}

// Two outcomes worth distinguishing when there's no energy to show.  If our
// frame hook never fired we're almost certainly losing the GameFrame hook to
// another mod; otherwise we're simply not in a world yet.  (The finer-grained
// "which pointer was null" cases aren't useful to a learner, so we don't split
// them out.)
const char *WhyNoEnergy() {
  if (g_frameCount == 0)
    return "Our per frame hook never fired. Another mod has likely taken the "
           "GameFrame hook. Disable other Canvas mods and retry.";
  return "Not in a world yet. Log in and load a realm.";
}

// Read current energy + cap.  The current value is XOR-obfuscated (keyed on its
// own address); cap is a plain float.  Returns false when not in world.
bool ReadEnergy(std::uintptr_t game, float &current, float &cap) {
  const std::uintptr_t e = ResolveEnergyStruct(game);
  if (!e)
    return false;
  current = DecodeXorFloat(e + OFF_ENERGY_LIVE);
  std::memcpy(&cap, reinterpret_cast<const void *>(e + OFF_ENERGY_CAP),
              sizeof(cap));
  return true;
}

// Write energy, clamped to [0, cap], re-applying the XOR so the engine reads
// our value back correctly.  Returns false when not in world.
bool WriteEnergy(std::uintptr_t game, float value) {
  const std::uintptr_t e = ResolveEnergyStruct(game);
  if (!e)
    return false;
  float cap = 0.0f;
  std::memcpy(&cap, reinterpret_cast<const void *>(e + OFF_ENERGY_CAP),
              sizeof(cap));
  if (cap <= 0.0f)
    cap = 1.0f;
  const float clamped = value < 0.0f ? 0.0f : (value > cap ? cap : value);
  // Live + snapshot are XOR'd; prev is a plain float.  Keep all three in sync
  // so the engine's next tick doesn't restore the old value from the snapshot.
  EncodeXorFloat(e + OFF_ENERGY_LIVE, clamped);
  EncodeXorFloat(e + OFF_ENERGY_SNAP, clamped);
  *reinterpret_cast<float *>(e + OFF_ENERGY_PREV) = clamped;
  return true;
}

// Our replacement for the engine's GameFrame: capture the Game pointer, keep
// energy pinned if requested, then call the original so the game still runs.
void GameFrame_hook(std::uintptr_t game) {
  ++g_frameCount;
  g_game = game;
  g_gameFrameOrig(game);
  if (g_alwaysFull)
    WriteEnergy(game, 1e9f); // clamped to cap inside WriteEnergy
}

// Backwards-scan from a body match to the function prologue.  ARM64 functions
// open by saving the frame pointer + link register: `stp x29, x30, [sp, #imm]!`
// (pre-indexed).  That encodes to 0xa98?7bfd, so we mask off the imm bits and
// match the rest.  We step back one 4-byte instruction at a time (ARM64 is
// fixed-width) until we hit that prologue or exhaust the window.
bool IsStpFpLrPreindexed(std::uint32_t insn) {
  return (insn & 0xffc07fffU) == 0xa9807bfdU;
}
std::uintptr_t FindFunctionStart(std::uintptr_t body, std::uintptr_t maxBack) {
  const std::uintptr_t min = body > maxBack ? body - maxBack : 0;
  for (std::uintptr_t a = body - sizeof(std::uint32_t); a >= min;
       a -= sizeof(std::uint32_t)) {
    if (IsStpFpLrPreindexed(*reinterpret_cast<const std::uint32_t *>(a)))
      return a;
    if (a == min)
      break;
  }
  return 0;
}

} // namespace

// ============================================================================
// Per-frame UI.  Canvas calls this inside an open ImGui window, so we just
// emit widgets directly.
// ============================================================================
void Menu() {
  // Canvas opens (Begin) the window for us, and without a size hint it inherits
  // a too-tall default.  We can't use SetNextWindowSize (that must run before
  // Begin, which the host already called), but SetWindowSize acts on the
  // current window.  Size once on first use, font relative so it stays
  // DPI-aware, and leave the user free to resize after.
  ImGui::SetWindowSize(ImVec2(ImGui::GetFontSize() * 16.0f, 0.0f),
                       ImGuiCond_FirstUseEver); // height 0 = auto-fit content

  // No title/name here. Canvas already shows the mod name in the window title
  // bar, so printing it again would just read "Energy Demo" twice.

  // If a startup scan failed the mod can't work; show why rather than letting
  // it look like "not in the world."  This fires when Sky updates and a
  // pattern/offset drifts. See the README caveat.
  if (g_scanError) {
    ImGui::TextColored(ImVec4(1.0f, 0.4f, 0.4f, 1.0f), "Setup failed:");
    ImGui::TextWrapped("%s", g_scanError);
    return;
  }

  float current = 0.0f, cap = 0.0f;
  const bool inWorld = ReadEnergy(g_game, current, cap);

  if (!inWorld) {
    ImGui::TextDisabled("No energy to show.");
    ImGui::TextWrapped("%s", WhyNoEnergy());
    ImGui::TextDisabled("(frames seen: %u)", g_frameCount);
    return;
  }

  ImGui::Text("Energy: %.2f / %.2f", current, cap);

  // Slider: drag to set energy live.  Writing every frame the slider is held
  // is fine. The engine reads our value back next tick.
  static float target = 0.0f;
  if (!ImGui::IsItemActive())
    target = current; // keep the slider synced to reality when not dragging
  if (ImGui::SliderFloat("Set", &target, 0.0f, cap, "%.1f"))
    WriteEnergy(g_game, target);

  if (ImGui::Button("Refill to full"))
    WriteEnergy(g_game, cap);
  ImGui::SameLine();
  if (ImGui::Button("Drain to empty"))
    WriteEnergy(g_game, 0.0f);

  // Hold-at-full: the GameFrame hook re-applies cap every frame while this is
  // on, so natural depletion can't win.
  ImGui::Checkbox("Always full", &g_alwaysFull);
}

// ============================================================================
// Canvas entry points (must be extern "C" so Canvas can dlsym them by name).
// ============================================================================

// Called once after the game library is loaded: resolve the two addresses we
// need (the avatar finder we call, the GameFrame we hook) and install the hook.
extern "C" void InitLate() {
  g_findLocalAvatar = reinterpret_cast<FindLocalAvatar_t>(
      CipherUtils::CipherScanPattern(PATTERN_FIND_LOCAL_AVATAR));
  if (g_findLocalAvatar == nullptr) {
    LOGE("findLocalAvatar pattern not found. Energy reads will fail.");
    g_scanError =
        "findLocalAvatar pattern not found. Sky may have updated. "
        "The offsets and patterns in main.cpp need to be found again.";
  } else {
    LOGI("findLocalAvatar @ %p", reinterpret_cast<void *>(g_findLocalAvatar));
  }

  const std::uintptr_t body =
      CipherUtils::CipherScanPattern(PATTERN_GAME_FRAME_BODY);
  if (body == 0) {
    LOGE("GameFrame pattern not found. Cannot capture Game pointer.");
    g_scanError = "GameFrame pattern not found. Sky may have updated. The "
                  "offsets and patterns in main.cpp need to be found again.";
    return;
  }
  const std::uintptr_t start = FindFunctionStart(body, MAX_GAME_FRAME_BACKSCAN);
  if (start == 0) {
    LOGE("GameFrame body matched @ %p but no prologue found nearby",
         reinterpret_cast<void *>(body));
    return;
  }

  // Install: route GameFrame through GameFrame_hook, saving the original into
  // g_gameFrameOrig.  set_Address(addr, false) == absolute address.
  (new CipherHook)
      ->set_Hook(reinterpret_cast<std::uintptr_t>(GameFrame_hook))
      ->set_Callback(reinterpret_cast<std::uintptr_t>(&g_gameFrameOrig))
      ->set_Address(start, false)
      ->Fire();

  if (g_gameFrameOrig == nullptr)
    LOGE("GameFrame hook failed to install @ %p",
         reinterpret_cast<void *>(start));
  else
    LOGI("GameFrame hook installed @ %p", reinterpret_cast<void *>(start));
}

// Called by Canvas to obtain our per-frame UI callback.
extern "C" func Start() { return &Menu; }
