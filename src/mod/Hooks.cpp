#include "mod/Hooks.h"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cmath>
#include <cstring>
#include <optional>
#include <string>
#include <thread>

#include <fmt/format.h>

#include "ll/api/memory/Hook.h"
#include "ll/api/memory/Symbol.h"
#include "ll/api/service/TargetedBedrock.h"

#include "mc/client/entity/systems/ClientInputUpdateSystem.h"
#include "mc/client/game/ClientInstance.h"
#include "mc/client/gui/controls/TextEditComponent.h"
#include "mc/client/gui/screens/ScreenView.h"
#include "mc/client/input/ClientMoveInputHandler.h"
#include "mc/client/player/LocalPlayer.h"
#include "mc/deps/ecs/Optional.h"
#include "mc/deps/vanilla_components/ActorDataFlagComponent.h"
#include "mc/deps/vanilla_components/MovementAbilitiesComponent.h"
#include "mc/deps/vanilla_components/MovementAttributesComponent.h"
#include "mc/deps/ecs/gamerefs_entity/EntityContext.h"
#include "mc/entity/components/ActorOwnerComponent.h"
#include "mc/entity/components/MobEffectsComponent.h"
#include "mc/entity/components/LocalMoveVelocityComponent.h"
#include "mc/entity/components/MoveInputComponent.h"
#include "mc/entity/components/PlayerInputModeComponent.h"
#include "mc/entity/components/PassengerComponent.h"
#include "mc/entity/components/RawMoveInputComponent.h"
#include "mc/entity/components/SneakingComponent.h"
#include "mc/entity/components/WasInWaterFlagComponent.h"
#include "mc/input/MoveInputState.h"
#include "mc/entity/systems/RotateAndSetVelocitySystem.h"
#include "mc/network/LoopbackPacketSender.h"
#include "mc/network/MinecraftPacketIds.h"
#include "mc/network/packet/PlayerAuthInputPacket.h"
#include "mc/world/actor/provider/PlayerMovement.h"

#include "mod/InvMove.h"
#include "mod/MoveInjector.h"

namespace invmove::hooks {
namespace {

using Flag = ::MoveInputState::Flag;

void setFlag(::MoveInputState& input, Flag flag, bool value = true) {
    input.mFlagValues->set(static_cast<size_t>(flag), value);
}

bool testFlag(::MoveInputState const& input, Flag flag) {
    return input.mFlagValues->test(static_cast<size_t>(flag));
}

std::uint32_t flagBits(::MoveInputState const& input) {
    std::uint32_t bits = 0;
    static_assert(sizeof(input.mFlagValues) >= sizeof(bits));
    std::memcpy(&bits, &input.mFlagValues, sizeof(bits));
    return bits;
}

// OR the injected keys into an input state, the same flags the game's own key handlers set.
void apply(::MoveInputState& input, Injection const& in) {
    if (in.up) setFlag(input, Flag::Up);
    if (in.down) setFlag(input, Flag::Down);
    if (in.left) setFlag(input, Flag::Left);
    if (in.right) setFlag(input, Flag::Right);
    if (in.sprint) setFlag(input, Flag::SprintDown);
    if (in.jump) {
        setFlag(input, Flag::JumpDown);
        setFlag(input, Flag::JumpInputCurrentlyDown);
    }
    if (in.jumpPressed) setFlag(input, Flag::JumpInputWasPressed);
    if (in.jumpReleased) setFlag(input, Flag::JumpInputWasReleased);
    if (in.sneak) {
        setFlag(input, Flag::SneakDown);
        setFlag(input, Flag::SneakInputCurrentlyDown);
    }
    if (in.sneakPressed) setFlag(input, Flag::SneakInputWasPressed);
    if (in.sneakReleased) setFlag(input, Flag::SneakInputWasReleased);
}

// Whether every held key we injected made it into the extracted input.
bool containsHeld(::MoveInputState const& input, Injection const& in) {
    return (!in.up || testFlag(input, Flag::Up)) && (!in.down || testFlag(input, Flag::Down))
        && (!in.left || testFlag(input, Flag::Left)) && (!in.right || testFlag(input, Flag::Right))
        && (!in.sprint || testFlag(input, Flag::SprintDown)) && (!in.jump || testFlag(input, Flag::JumpDown))
        && (!in.sneak || testFlag(input, Flag::SneakDown));
}

// Optional<T const> names its storage with a const element type, but the object behind
// it is the registry's ordinary storage for T, the same type EntityContext reads.
template <class T>
auto* storageOf(::Optional<T const> const& component) {
    using Storage = ::entt::storage_type_t<T, ::EntityId>;
    return reinterpret_cast<Storage const*>(component.mEnTTStorage);
}

template <class T>
bool has(::Optional<T const> const& component) {
    auto* storage = storageOf(component);
    return storage != nullptr && storage->contains(component.mEntity);
}

template <class T>
T const* tryGet(::Optional<T const> const& component) {
    return has(component) ? &storageOf(component)->get(component.mEntity) : nullptr;
}

bool localPlayerIsFlying() {
    if (auto client = ll::service::getClientInstance()) {
        if (auto* player = client->getLocalPlayer()) {
            return player->isFlying();
        }
    }
    return false;
}

// ---- Shared state (all on the game's main thread, except the atomics) ----

// The injection worked out on the latest frame. The input-tick hook reuses it.
Injection latest{};

// Flags in the player's MoveInputComponent that we set ourselves, so we only ever
// clear our own and never a key the game registered.
struct Owned {
    bool up{}, down{}, left{}, right{}, jump{}, sneak{}, sprint{};
} owned{};

// The local player's MoveInputComponent (refreshed every frame), so the velocity hook
// only ever touches the local player and never other players or mobs.
::MoveInputComponent* localMoveInput = nullptr;

// The move vector the game itself computed for our keys this tick (update stage).
::Vec2 injectedMove{};
bool   haveInjectedMove = false;

// Same convention as the game: x is left(+)/right(-), y is forward(+)/back(-).
::Vec2 manualMove(Injection const& in) {
    float x = (in.left ? 1.0f : 0.0f) - (in.right ? 1.0f : 0.0f);
    float y = (in.up ? 1.0f : 0.0f) - (in.down ? 1.0f : 0.0f);
    if (x != 0.0f && y != 0.0f) {
        x *= 0.70710678f;
        y *= 0.70710678f;
    }
    return ::Vec2{x, y};
}

// A jump press seen on a frame, held until an input tick uses it.
bool pendingJumpPress = false;

using MoveFlag = ::MoveInputComponent::Flag;

std::uint16_t moveFlagBits(::MoveInputComponent const& mi) {
    std::uint16_t bits = 0;
    std::memcpy(&bits, &mi.mFlagValues, sizeof(bits));
    return bits;
}

// The component-level flags the jump and sprint systems read. The game clears these
// (with the rest of the input) while a screen is open, so set them for held keys.
bool wantSprint();

void applyMoveFlags(::MoveInputComponent& mi, Injection const& in) {
    if (in.jump) mi.mFlagValues->set(static_cast<size_t>(MoveFlag::Jumping), true);
    if (in.sprint || wantSprint()) mi.mFlagValues->set(static_cast<size_t>(MoveFlag::Sprinting), true);
}

// Vanilla sprint speed is 1.3x walking speed.
constexpr float kSprintFactor = 1.3f;

// Sprinting with a screen open works like vanilla: it starts with the sprint key (or
// carries over if you were already sprinting when the screen opened) and lasts until you
// stop moving forward. Letting go of the sprint key alone doesn't stop it.
bool menuSprint     = false;
bool wasInAllowed   = false;
// Whether you were sprinting on the last frame before a screen opened. The game drops
// sprint in the same tick the screen opens, so it has to be remembered from before.
bool sprintingBeforeScreen = false;

bool localPlayerSprintingNow();

void updateMenuSprint() {
    bool allowed = inAllowedScreen();
    if (allowed && !wasInAllowed) {
        // Keep a sprint you opened the screen with.
        menuSprint = sprintingBeforeScreen || localPlayerSprintingNow();
    }
    wasInAllowed = allowed;
    if (!allowed) {
        menuSprint            = false;
        sprintingBeforeScreen = localPlayerSprintingNow();
        return;
    }
    if (!latest.up || latest.down) {
        menuSprint = false;
    } else if (latest.sprint) {
        menuSprint = true;
    }
}

bool wantSprint() { return inAllowedScreen() && menuSprint && latest.up && !latest.down; }

// Troubleshooting: per-tick horizontal movement, logged in batches of 40 ticks.
struct Track {
    bool        havePrev = false;
    float       prevX = 0, prevZ = 0;
    int         count = 0;
    float       maxDelta = 0;
    std::string line;
} track;

void trackTick(bool injecting) {
    auto& config = InvMove::getInstance().getConfig();
    if (!config.debugLog) return;
    auto client = ll::service::getClientInstance();
    if (!client) return;
    auto* player = client->getLocalPlayer();
    if (player == nullptr) return;
    auto const& pos = player->getPosition();
    if (track.havePrev) {
        float dx = pos.x - track.prevX, dz = pos.z - track.prevZ;
        float d  = std::sqrt(dx * dx + dz * dz);
        if (d > track.maxDelta) track.maxDelta = d;
        track.line += fmt::format(" {:.3f}{}{}", d, player->isSprinting() ? "s" : "", injecting ? "*" : "");
        if (++track.count >= 40) {
            if (track.maxDelta > 0.01f) {
                InvMove::getInstance().getSelf().getLogger().info(
                    "[track] {} ticks, blocks moved per tick (s=sprinting, *=mod injecting):{}",
                    track.count, track.line);
            }
            track.count    = 0;
            track.maxDelta = 0;
            track.line.clear();
        }
    }
    track.havePrev = true;
    track.prevX    = pos.x;
    track.prevZ    = pos.z;
}

// ---- PlayerMovement::clearInputState ----
// While a screen is open the game wipes the player's processed input every tick with this
// function, after the input update and before movement. LeviLamina doesn't export it, so
// it's looked up by name at runtime; when found, our keys go back in right after the wipe
// and every movement system (sprint, packets to the server) sees normal input.
using ClearInputStateFn = void (*)(::MoveInputComponent&);
void*                     clearTarget   = nullptr;
ClearInputStateFn         clearOriginal = nullptr;
bool                      clearHooked   = false;
std::atomic<std::uint64_t> clearCalls{0}, clearRestores{0};

void clearInputStateDetour(::MoveInputComponent& input);

// No sprinting inside menus (the game drops the speed bonus there, and a client/server
// mismatch makes movement choppy). Remove every trace of sprint from the input.
void stripSprint(::MoveInputComponent& mi) {
    mi.mFlagValues->set(static_cast<size_t>(MoveFlag::Sprinting), false);
    setFlag(mi.mInputState.get(), Flag::SprintDown, false);
    setFlag(mi.mRawInputState.get(), Flag::SprintDown, false);
}

// Sprint speed inside menus. The game drops the sprint bonus while a screen is open but
// moves you with the speed cached in MovementAttributesComponent, so set that to vanilla
// sprint speed (1.3x walking) while sprint is held. The server is told you're sprinting,
// so both sides move at the same speed.
struct SpeedOverride {
    bool  pending = false; // written this tick, restore after movement
    float base    = 0.0f;  // the game's own value
    float written = 0.0f;  // what we wrote
} speedOverride;
std::atomic<float> dbgSpeedBase{0}, dbgSpeedWritten{0}, dbgSpeedNow{0};

std::optional<float>* localMovementSpeed() {
    auto client  = ll::service::getClientInstance();
    auto* player = client ? client->getLocalPlayer() : nullptr;
    if (player == nullptr) return nullptr;
    auto attrs = player->getEntityContext().tryGetComponent<::MovementAttributesComponent>();
    if (!attrs) return nullptr;
    return &attrs->mMovementSpeed.get();
}

// Put the game's own speed back once this tick's movement is done.
void restoreSprintSpeed() {
    if (!speedOverride.pending) return;
    speedOverride.pending = false;
    if (auto* speed = localMovementSpeed(); speed && speed->has_value() && **speed == speedOverride.written) {
        *speed = speedOverride.base;
    }
}

// Raise the speed to sprint speed for this tick's movement only (called right before it).
void applySprintSpeed() {
    restoreSprintSpeed();
    auto* speed = localMovementSpeed();
    if (speed == nullptr || !speed->has_value()) return;
    dbgSpeedNow = **speed;
    if (clearHooked || !wantSprint()) return;
    speedOverride.base    = **speed;
    speedOverride.written = speedOverride.base * kSprintFactor;
    speedOverride.pending = true;
    *speed                = speedOverride.written;
    dbgSpeedBase          = speedOverride.base;
    dbgSpeedWritten       = speedOverride.written;
}

bool localPlayerSprintingNow() {
    if (auto client = ll::service::getClientInstance()) {
        if (auto* player = client->getLocalPlayer()) {
            return player->isSprinting();
        }
    }
    return false;
}

// Held keys plus a pending jump press, for the input-tick hooks.
Injection tickInjection(Injection const& from, bool consumeJumpPress) {
    Injection in = from;
    in.jumpPressed  = pendingJumpPress && in.jump;
    in.jumpReleased = in.sneakPressed = in.sneakReleased = false;
    if (consumeJumpPress) pendingJumpPress = false;
    return in;
}

void clearInputStateDetour(::MoveInputComponent& input) {
    ++clearCalls;
    clearOriginal(input);
    if (localMoveInput == nullptr || &input != localMoveInput) {
        return;
    }
    Injection in = tickInjection(latest, false);
    if (!in.anyHeld()) {
        return;
    }
    ++clearRestores;
    apply(input.mInputState.get(), in);
    applyMoveFlags(input, in);
    if (in.movesHorizontally()) {
        input.mMove = haveInjectedMove ? injectedMove : manualMove(in);
    }
}

// Troubleshooting counters.
std::atomic<std::uint64_t> extractCalls{0};
std::atomic<std::uint64_t> renderCalls{0};
std::atomic<std::uint64_t> directWrites{0};
std::atomic<std::uint64_t> updateCalls{0};
std::atomic<std::uint64_t> updateInjects{0};
std::atomic<std::uint64_t> velocityCalls{0};
std::atomic<std::uint64_t> velocityLocal{0};
std::atomic<std::uint64_t> velocityInjects{0};
std::atomic<float>         dbgVelMoveBefore{0}, dbgVelSpeed{0};
std::atomic<std::uint32_t> dbgMfUpdBefore{0}, dbgMfUpdAfter{0}, dbgMfVelBefore{0};
std::atomic<bool>          dbgSprinting{false};
std::atomic<std::uint64_t> authPackets{0}, authPatched{0};
std::atomic<std::uint64_t> sprintStopsBlocked{0}, sprintRestarts{0};
std::atomic<float>         dbgPktMoveY{0}, dbgPktRawMoveY{0}, dbgPktAnalogY{0}, dbgPktPosDeltaSq{0};
std::atomic<bool>          dbgPktUp{false}, dbgPktSprinting{false};
std::atomic<std::uint32_t> dbgUpdBefore{0}, dbgUpdAfterOrigin{0}, dbgUpdFinal{0};
std::atomic<float>         dbgMoveAfterOrigin{0}, dbgMoveFinal{0};
std::atomic<std::uint32_t> dbgExtractOut{0};
std::atomic<float>         dbgExtractMove{0};
std::atomic<bool>          debugThreadRun{false};
std::thread                debugThread;

auto lastFrameUpdate = std::chrono::steady_clock::time_point{};
auto lastDebugLog    = std::chrono::steady_clock::time_point{};

// Set or clear one of "our" flags in the player's raw input state.
void own(::MoveInputState& state, Flag flag, bool want, bool& ownedFlag) {
    if (want) {
        setFlag(state, flag, true);
        ownedFlag = true;
    } else if (ownedFlag) {
        setFlag(state, flag, false);
        ownedFlag = false;
    }
}

// Per-frame path: write the held keys straight into the local player's MoveInputComponent,
// the state the game's own keyboard handler writes and the input tick reads. While a screen
// is open the game stops delivering movement keys, so we keep that state up to date ourselves.
void frameUpdate() {
    auto now = std::chrono::steady_clock::now();
    // Several screens render each frame (HUD + inventory + overlays): update once per ~frame.
    if (now - lastFrameUpdate < std::chrono::milliseconds(4)) {
        return;
    }
    lastFrameUpdate = now;

    auto& mod    = InvMove::getInstance();
    auto& config = mod.getConfig();
    auto  client = ll::service::getClientInstance();

    latest = computeInjection();
    updateMenuSprint();
    if (latest.jumpPressed) pendingJumpPress = true;
    if (!latest.jump) pendingJumpPress = false;

    ::MoveInputComponent* moveInput = nullptr;
    if (client && client->getLocalPlayer() != nullptr) {
        moveInput = ::ClientMoveInputHandler::getMoveInput(*client);
    }
    localMoveInput = moveInput;
    if (moveInput != nullptr) {
        auto& state = moveInput->mRawInputState.get();
        own(state, Flag::Up, latest.up, owned.up);
        own(state, Flag::Down, latest.down, owned.down);
        own(state, Flag::Left, latest.left, owned.left);
        own(state, Flag::Right, latest.right, owned.right);
        own(state, Flag::SprintDown, latest.sprint, owned.sprint);
        bool hadJump = owned.jump;
        own(state, Flag::JumpDown, latest.jump, owned.jump);
        owned.jump = hadJump;
        own(state, Flag::JumpInputCurrentlyDown, latest.jump, owned.jump);
        bool hadSneak = owned.sneak;
        own(state, Flag::SneakDown, latest.sneak, owned.sneak);
        owned.sneak = hadSneak;
        own(state, Flag::SneakInputCurrentlyDown, latest.sneak, owned.sneak);
        if (latest.anyHeld()) {
            ++directWrites;
        }
        if (inAllowedScreen() && !wantSprint()) {
            stripSprint(*moveInput);
            if (auto* player = client->getLocalPlayer(); player && player->isSprinting()) {
                player->setSprinting(false);
            }
        }
        // Sprinting is player state, not just input: start it the way double-tapping W
        // or holding the sprint key does in game. The game stops it as usual.
        if (auto* player = client->getLocalPlayer()) {
            if (wantSprint() && !player->isSprinting()) {
                player->setSprinting(true);
            }
            dbgSprinting = player->isSprinting();
        }
    } else {
        owned = {};
    }

    if (config.debugLog && now - lastDebugLog > std::chrono::seconds(3)) {
        lastDebugLog = now;
        auto& logger = mod.getSelf().getLogger();
        logger.info(
            "[debug] seen {} | {} | inject up={} down={} left={} right={} jump={} sprint={} | moveInput={}",
            lastScreenInfo(),
            describeScreens(),
            latest.up,
            latest.down,
            latest.left,
            latest.right,
            latest.jump,
            latest.sprint,
            moveInput != nullptr
        );
        if (moveInput != nullptr) {
            logger.info(
                "[debug] rawInputState=0x{:07x} inputState=0x{:07x} move=({:.2f},{:.2f})",
                flagBits(moveInput->mRawInputState.get()),
                flagBits(moveInput->mInputState.get()),
                moveInput->mMove->x,
                moveInput->mMove->y
            );
            logger.info(
                "[debug] extractOut=0x{:07x} rawMoveY={:.2f} | update before=0x{:07x} afterOrigin=0x{:07x} final=0x{:07x} moveY afterOrigin={:.2f} final={:.2f}",
                dbgExtractOut.load(), dbgExtractMove.load(), dbgUpdBefore.load(), dbgUpdAfterOrigin.load(),
                dbgUpdFinal.load(), dbgMoveAfterOrigin.load(), dbgMoveFinal.load()
            );
            logger.info(
                "[debug] speed now={:.4f} base={:.4f} written={:.4f} menuSprint={} | velocity: calls={} local={} injects={} moveYBefore={:.2f} speedSq={:.4f} | moveFlags updBefore=0x{:03x} updAfter=0x{:03x} velBefore=0x{:03x} sprinting={}",
                dbgSpeedNow.load(), dbgSpeedBase.load(), dbgSpeedWritten.load(), menuSprint, velocityCalls.load(), velocityLocal.load(), velocityInjects.load(),
                dbgVelMoveBefore.load(), dbgVelSpeed.load(), dbgMfUpdBefore.load(), dbgMfUpdAfter.load(),
                dbgMfVelBefore.load(), dbgSprinting.load()
            );
            logger.info(
                "[debug] clear: hooked={} calls={} restores={} | sprint: stopsBlocked={} restarts={} | packet: sent={} patched={} | before patch: moveY={:.2f} rawMoveY={:.2f} analogY={:.2f} up={} sprinting={} posDeltaSq={:.5f}",
                clearHooked, clearCalls.load(), clearRestores.load(), sprintStopsBlocked.load(), sprintRestarts.load(), authPackets.load(), authPatched.load(), dbgPktMoveY.load(), dbgPktRawMoveY.load(),
                dbgPktAnalogY.load(), dbgPktUp.load(), dbgPktSprinting.load(), dbgPktPosDeltaSq.load()
            );
        }
    }
}

using AuthInput = ::PlayerAuthInputPacketPayload::InputData;

void setAuth(::PlayerAuthInputPacket& packet, AuthInput flag) {
    packet.mInputData->mContainer.set(static_cast<size_t>(flag), true);
}

bool hasAuth(::PlayerAuthInputPacket const& packet, AuthInput flag) { return packet.mInputData->contains(flag); }

bool localPlayerIsSprinting() {
    if (auto client = ll::service::getClientInstance()) {
        if (auto* player = client->getLocalPlayer()) {
            return player->isSprinting();
        }
    }
    return false;
}

// The input packet the client sends the server every tick. While a screen is open the
// game builds it from the cleared input, so the server thinks you're standing still and
// keeps pulling you back. Add the held keys so client and server agree.
void patchAuthInput(::PlayerAuthInputPacket& packet) {
    ++authPackets;
    Injection in = tickInjection(latest, false);
    dbgPktMoveY      = packet.mMove->y;
    dbgPktRawMoveY   = packet.mRawMoveVector->y;
    dbgPktAnalogY    = packet.mAnalogMoveVector->y;
    dbgPktUp         = hasAuth(packet, AuthInput::Up);
    dbgPktSprinting  = hasAuth(packet, AuthInput::Sprinting);
    auto const& d    = packet.mPosDelta.get();
    dbgPktPosDeltaSq = d.x * d.x + d.z * d.z;
    if (inAllowedScreen() && !wantSprint()) {
        auto& bits = packet.mInputData->mContainer;
        bits.set(static_cast<size_t>(AuthInput::Sprinting), false);
        bits.set(static_cast<size_t>(AuthInput::StartSprinting), false);
        bits.set(static_cast<size_t>(AuthInput::SprintDown), false);
        // Always: the server must not keep sprinting while the client walks.
        setAuth(packet, AuthInput::StopSprinting);
    }
    if (!in.anyHeld()) {
        return;
    }
    ++authPatched;
    if (in.up) setAuth(packet, AuthInput::Up);
    if (in.down) setAuth(packet, AuthInput::Down);
    if (in.left) setAuth(packet, AuthInput::Left);
    if (in.right) setAuth(packet, AuthInput::Right);
    if (in.up && in.left) setAuth(packet, AuthInput::UpLeft);
    if (in.up && in.right) setAuth(packet, AuthInput::UpRight);
    if (in.down && in.left) setAuth(packet, AuthInput::DownLeft);
    if (in.down && in.right) setAuth(packet, AuthInput::DownRight);
    if (in.jump) {
        setAuth(packet, AuthInput::JumpDown);
        setAuth(packet, AuthInput::JumpCurrentRaw);
    }
    if (in.sprint) setAuth(packet, AuthInput::SprintDown);
    if (localPlayerIsSprinting()) setAuth(packet, AuthInput::Sprinting);
    if (!clearHooked && wantSprint()) {
        // Keep the server sprinting steadily, matching the client's sprint speed below.
        packet.mInputData->mContainer.set(static_cast<size_t>(AuthInput::StopSprinting), false);
        setAuth(packet, AuthInput::Sprinting);
        setAuth(packet, AuthInput::SprintDown);
        setAuth(packet, AuthInput::StartSprinting);
    }
    if (in.movesHorizontally()) {
        ::Vec2 move = haveInjectedMove ? injectedMove : manualMove(in);
        if (packet.mMove->x == 0.0f && packet.mMove->y == 0.0f) packet.mMove = move;
        if (packet.mRawMoveVector->x == 0.0f && packet.mRawMoveVector->y == 0.0f) packet.mRawMoveVector = move;
    }
}

} // namespace

// Runs every client tick for the local player: copies the keyboard/controller state
// into the player's raw movement input. Backup path in case the per-frame write above
// is overwritten before the tick reads it.
LL_TYPE_STATIC_HOOK(
    ExtractRawHIDInputHook,
    ll::memory::HookPriority::Normal,
    ::ClientInputUpdateSystem,
    &::ClientInputUpdateSystem::extractRawHIDInput,
    void,
    ::MovementAbilitiesComponent const&         abilities,
    ::MoveInputComponent const&                 moveInput,
    ::ActorDataFlagComponent const&             synchedActorData,
    ::RawMoveInputComponent&                    rawMoveInput,
    ::Optional<::SneakingComponent const>       sneaking,
    ::Optional<::WasInWaterFlagComponent const> isInWater
) {
    ++extractCalls;
    Injection in = latest;
    // Edges are one-shot: hand them to this tick only.
    latest.jumpPressed = latest.jumpReleased = latest.sneakPressed = latest.sneakReleased = false;
    if (!in.any()) {
        origin(abilities, moveInput, synchedActorData, rawMoveInput, sneaking, isInWater);
        return;
    }

    auto&            source = const_cast<::MoveInputComponent&>(moveInput);
    ::MoveInputState saved  = source.mRawInputState.get();
    apply(source.mRawInputState.get(), in);
    origin(abilities, moveInput, synchedActorData, rawMoveInput, sneaking, isInWater);
    source.mRawInputState.get() = saved;

    auto&       output     = rawMoveInput.mRawInput.get();
    auto const& move       = rawMoveInput.mRawMove.get();
    bool        vectorLost = in.movesHorizontally() && move.x == 0.0f && move.y == 0.0f;
    if (!containsHeld(output, in) || vectorLost) {
        apply(output, in);
        rawMoveInput.mRawMove = ::PlayerMovement::calculateMoveVector(
            output,
            localPlayerIsFlying(),
            synchedActorData,
            has(isInWater),
            tryGet(sneaking)
        );
    }
    dbgExtractOut  = flagBits(output);
    dbgExtractMove = rawMoveInput.mRawMove->y;
}

// Next stage of the input tick: turns the processed input into player state. While a
// screen is open the game hands this stage an empty input, so we put the held keys
// back here too and make sure the move vector survives.
LL_TYPE_STATIC_HOOK(
    UpdatePlayerStateHook,
    ll::memory::HookPriority::Normal,
    ::ClientInputUpdateSystem,
    &::ClientInputUpdateSystem::inputHandlerUpdatePlayerState,
    void,
    ::MovementAbilitiesComponent const&         abilities,
    ::MobEffectsComponent const&                mobEffects,
    ::ActorDataFlagComponent const&             synchedActorData,
    ::ActorOwnerComponent&                      actorOwner,
    ::MoveInputComponent&                       moveInput,
    ::Optional<::PassengerComponent const>      isRiding,
    ::Optional<::WasInWaterFlagComponent const> isInWater
) {
    ++updateCalls;
    Injection in     = tickInjection(latest, false);
    bool      inject = in.anyHeld() && !has(isRiding);
    trackTick(inject);
    auto&     state  = moveInput.mInputState.get();
    dbgUpdBefore     = flagBits(state);
    dbgMfUpdBefore   = moveFlagBits(moveInput);
    if (inject) {
        apply(state, in);
        applyMoveFlags(moveInput, in);
        if (in.movesHorizontally()) {
            moveInput.mMove = ::PlayerMovement::calculateMoveVector(
                state, localPlayerIsFlying(), synchedActorData, has(isInWater), nullptr);
        }
    }
    origin(abilities, mobEffects, synchedActorData, actorOwner, moveInput, isRiding, isInWater);
    dbgUpdAfterOrigin = flagBits(state);
    dbgMoveAfterOrigin = moveInput.mMove->y;
    if (inject) {
        ++updateInjects;
        if (!containsHeld(state, in)) {
            apply(state, in);
        }
        applyMoveFlags(moveInput, in);
        auto const& move = moveInput.mMove.get();
        if (in.movesHorizontally() && move.x == 0.0f && move.y == 0.0f) {
            moveInput.mMove = ::PlayerMovement::calculateMoveVector(
                state, localPlayerIsFlying(), synchedActorData, has(isInWater), nullptr);
        }
    }
    if (inAllowedScreen() && !wantSprint() && localMoveInput != nullptr && &moveInput == localMoveInput) {
        stripSprint(moveInput);
    }
    if (inject && in.movesHorizontally()) {
        injectedMove     = moveInput.mMove.get();
        haveInjectedMove = injectedMove.x != 0.0f || injectedMove.y != 0.0f;
    } else {
        haveInjectedMove = false;
    }
    dbgUpdFinal   = flagBits(state);
    dbgMfUpdAfter = moveFlagBits(moveInput);
    dbgMoveFinal = moveInput.mMove->y;
}

// Turns the player's move input into walking velocity. While a screen is open the game
// clears the move input after the update stage, so this is the last place to put it back.
LL_TYPE_STATIC_HOOK(
    RotateAndSetVelocityHook,
    ll::memory::HookPriority::Normal,
    ::RotateAndSetVelocitySystem,
    &::RotateAndSetVelocitySystem::doTick,
    void,
    ::MoveInputComponent const&       input,
    ::PlayerInputModeComponent const& inputMode,
    ::LocalMoveVelocityComponent&     localVelocity
) {
    ++velocityCalls;
    auto& mi    = const_cast<::MoveInputComponent&>(input);
    bool  local = localMoveInput != nullptr && &mi == localMoveInput;
    if (local) {
        ++velocityLocal;
        dbgVelMoveBefore = mi.mMove->y;
        dbgMfVelBefore   = moveFlagBits(mi);
        Injection in     = tickInjection(latest, true);
        if (inAllowedScreen() && !wantSprint()) {
            stripSprint(mi);
        }
        if (in.anyHeld()) {
            apply(mi.mInputState.get(), in);
            applyMoveFlags(mi, in);
            auto const& move = mi.mMove.get();
            if (in.movesHorizontally() && move.x == 0.0f && move.y == 0.0f) {
                mi.mMove = haveInjectedMove ? injectedMove : manualMove(in);
            }
            ++velocityInjects;
            // The game cancels sprint while a screen is open; keep it on for this tick.
            if (!clearHooked && wantSprint()) {
                if (auto client = ll::service::getClientInstance()) {
                    if (auto* player = client->getLocalPlayer(); player && !player->isSprinting()) {
                        ++sprintRestarts;
                        player->setSprinting(true);
                    }
                }
            }
        }
    }
    origin(input, inputMode, localVelocity);
    if (local) {
        applySprintSpeed();
    }
    if (local) {
        auto const& v = localVelocity.mValue.get();
        dbgVelSpeed   = v.x * v.x + v.z * v.z;
    }
}

// The game stops sprinting every tick while a screen is open, because it sees no input
// at that point. Ignore those stops while sprint and forward are held in a menu; any
// other stop (letting go, closing the screen) goes through as usual.
LL_TYPE_INSTANCE_HOOK(
    SetSprintingHook,
    ll::memory::HookPriority::Normal,
    ::LocalPlayer,
    &::LocalPlayer::$setSprinting,
    void,
    bool isSprinting
) {
    if (!isSprinting && wantSprint()) {
        ++sprintStopsBlocked;
        return;
    }
    origin(isSprinting);
}

// Every packet the client sends to the server goes through here, local worlds included.
LL_TYPE_INSTANCE_HOOK(
    SendToServerHook,
    ll::memory::HookPriority::Normal,
    ::LoopbackPacketSender,
    &::LoopbackPacketSender::$sendToServer,
    void,
    ::Packet& packet
) {
    if (packet.getId() == ::MinecraftPacketIds::PlayerAuthInputPacket) {
        auto& auth = static_cast<::PlayerAuthInputPacket&>(packet);
        restoreSprintSpeed();
        patchAuthInput(auth);
    }
    origin(packet);
}

// Every visible screen renders each frame, including the HUD, so this is a reliable
// per-frame callback on the main thread.
LL_TYPE_INSTANCE_HOOK(
    ScreenViewRenderHook,
    ll::memory::HookPriority::Normal,
    ::ScreenView,
    &::ScreenView::render,
    void,
    ::UIRenderContext& uiRenderContext
) {
    ++renderCalls;
    frameUpdate();
    origin(uiRenderContext);
}

// Text boxes (creative search, anvil, ...) report when they're selected for typing.
LL_TYPE_INSTANCE_HOOK(
    TextEditSelectedHook,
    ll::memory::HookPriority::Normal,
    ::ScreenView,
    &::ScreenView::_fireSelectedStateChangeEvent,
    void,
    ::TextEditComponent const& textEditComponent,
    bool                       state
) {
    onTextEditSelected(&textEditComponent, state);
    origin(textEditComponent, state);
}

// Also treat losing focus as deselection, in case no deselect event is sent.
LL_TYPE_INSTANCE_HOOK(
    TextEditFocusHook,
    ll::memory::HookPriority::Normal,
    ::TextEditComponent,
    &::TextEditComponent::handleFocusSet,
    void,
    bool focused
) {
    if (!focused) {
        onTextEditSelected(static_cast<::TextEditComponent const*>(this), false);
    }
    origin(focused);
}

namespace {
bool inputHooked  = false;
bool updateHooked = false;
bool velocityHooked = false;
bool sendHooked = false;
bool sprintHooked = false;
bool renderHooked = false;
bool textHooked   = false;
bool focusHooked  = false;
} // namespace

bool install() {
    auto& mod    = InvMove::getInstance();
    auto& logger = mod.getSelf().getLogger();
    resetInjector();
    latest = {};
    owned  = {};
    localMoveInput   = nullptr;
    pendingJumpPress = false;
    haveInjectedMove = false;

    clearTarget = ll::memory::SymbolView("?clearInputState@PlayerMovement@@YAXAEAUMoveInputComponent@@@Z").resolve(true);
    int clearResult = -1;
    if (clearTarget != nullptr) {
        clearResult = ll::memory::hook(
            clearTarget,
            reinterpret_cast<ll::memory::FuncPtr>(&clearInputStateDetour),
            reinterpret_cast<ll::memory::FuncPtr*>(&clearOriginal),
            ll::memory::HookPriority::Normal
        );
    }
    clearHooked = clearResult == 0;
    if (clearHooked) {
        logger.debug("Full movement mode: the game's menu input wipe is handled directly");
    } else {
        logger.debug("Compatibility movement mode (clearInputState not found, code {})", clearResult);
    }

    int renderResult = ScreenViewRenderHook::hook();
    int inputResult  = ExtractRawHIDInputHook::hook();
    int updateResult = UpdatePlayerStateHook::hook();
    updateHooked     = updateResult == 0;
    int velocityResult = RotateAndSetVelocityHook::hook();
    velocityHooked     = velocityResult == 0;
    int sendResult     = SendToServerHook::hook();
    sendHooked         = sendResult == 0;
    int sprintResult   = SetSprintingHook::hook();
    sprintHooked       = sprintResult == 0;
    int textResult   = TextEditSelectedHook::hook();
    int focusResult  = TextEditFocusHook::hook();
    renderHooked     = renderResult == 0;
    inputHooked      = inputResult == 0;
    textHooked       = textResult == 0;
    focusHooked      = focusResult == 0;

    if (mod.getConfig().debugLog) {
        logger.info(
            "[debug] hook results: render={} input={} update={} velocity={} send={} sprint={} textSelect={} textFocus={}",
            renderResult,
            inputResult,
            updateResult,
            velocityResult,
            sendResult,
            sprintResult,
            textResult,
            focusResult
        );
        debugThreadRun = true;
        debugThread    = std::thread([&logger] {
            auto next = std::chrono::steady_clock::now();
            while (debugThreadRun) {
                std::this_thread::sleep_for(std::chrono::milliseconds(200));
                if (std::chrono::steady_clock::now() < next) continue;
                next += std::chrono::seconds(5);
                logger.info(
                    "[debug] calls: render={} inputTick={} directWrites={} updateState={} updateInjects={}",
                    renderCalls.load(),
                    extractCalls.load(),
                    directWrites.load(),
                    updateCalls.load(),
                    updateInjects.load()
                );
            }
        });
    }

    if (!renderHooked && !inputHooked) {
        logger.error("Hooking the game failed (render code {}, input code {})", renderResult, inputResult);
        return false;
    }
    if (!textHooked) {
        logger.warn("Couldn't detect text boxes; you'll also move while typing in creative search or anvils");
    }
    return true;
}

void uninstall() {
    debugThreadRun = false;
    if (debugThread.joinable()) debugThread.join();
    if (focusHooked) TextEditFocusHook::unhook();
    if (textHooked) TextEditSelectedHook::unhook();
    if (clearHooked) ll::memory::unhook(clearTarget, reinterpret_cast<ll::memory::FuncPtr>(&clearInputStateDetour));
    clearHooked = false;
    if (sprintHooked) SetSprintingHook::unhook();
    if (sendHooked) SendToServerHook::unhook();
    if (velocityHooked) RotateAndSetVelocityHook::unhook();
    if (updateHooked) UpdatePlayerStateHook::unhook();
    if (inputHooked) ExtractRawHIDInputHook::unhook();
    if (renderHooked) ScreenViewRenderHook::unhook();
    inputHooked = updateHooked = velocityHooked = sendHooked = sprintHooked = renderHooked = textHooked = focusHooked = false;
    resetInjector();
}

} // namespace invmove::hooks
