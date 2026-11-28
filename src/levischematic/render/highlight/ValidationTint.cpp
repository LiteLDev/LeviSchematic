#include "levischematic/render/highlight/ValidationTint.h"

#include "levischematic/app/bootstrap/LeviSchematic.h"
#include "levischematic/schematic/placement/service/PlacementService.h"
#include "levischematic/shared/geometry/PositionUtils.h"
#include "levischematic/verifier/model/VerifierTypes.h"


#include "ll/api/memory/Hook.h"
#include "ll/api/service/Bedrock.h"

#include "mc/client/game/ClientInstance.h"
#include "mc/client/player/LocalPlayer.h"
#include "mc/client/renderer/Tessellator.h"
#include "mc/client/renderer/block/BlockTessellator.h"
#include "mc/client/renderer/chunks/RenderChunkCoordinator.h"
#include "mc/client/renderer/game/LevelRenderer.h"
#include "mc/deps/minecraft_renderer/renderer/MeshData.h"
#include "mc/world/level/BlockPos.h"
#include "mc/world/level/BlockSource.h"
#include "mc/world/level/dimension/DimensionType.h"

#include <algorithm>
#include <atomic>
#include <bitset>
#include <cmath>

namespace levischematic::render {
namespace {

struct TintSnapshot {
    int         dimension   = 0;
    void const* chunkSource = nullptr;

    std::unordered_map<uint64_t, uint32_t> colors;
};

std::atomic<std::shared_ptr<TintSnapshot const>> gSnapshot;

uint32_t packColor(std::array<float, 4> const& color) {
    auto channel = [](float value) {
        return static_cast<uint32_t>(std::clamp(static_cast<int>(std::lround(value * 255.0f)), 0, 255));
    };
    return channel(color[0]) | (channel(color[1]) << 8) | (channel(color[2]) << 16) | (channel(color[3]) << 24);
}

uint32_t blend(uint32_t original, uint32_t tint) {
    uint32_t const weight = tint >> 24;
    uint32_t       result = original & 0xFF000000u;
    for (int shift = 0; shift < 24; shift += 8) {
        uint32_t const from  = (original >> shift) & 0xFFu;
        uint32_t const to    = (tint >> shift) & 0xFFu;
        result              |= ((from * (255u - weight) + to * weight + 127u) / 255u) << shift;
    }
    return result;
}

thread_local int gDepth = 0;

template <class Call>
auto tessellateTinted(BlockTessellator& self, Tessellator& tessellator, BlockPos const& pos, Call&& call) {
    if (gDepth != 0) {
        ++gDepth;
        auto result = call();
        --gDepth;
        return result;
    }
    auto snapshot = gSnapshot.load(std::memory_order_acquire);
    if (!snapshot || snapshot->colors.empty()) return call();
    BlockSource* region = self.mRegion;
    auto const&  colors = tessellator.mMeshData->mColors.get();
    auto const   start  = colors.size();
    ++gDepth;
    auto result = call();
    --gDepth;
    if (!region || static_cast<int>(region->getDimensionId()) != snapshot->dimension) return result;
    auto found = snapshot->colors.find(util::encodePosKey(pos));
    if (found == snapshot->colors.end()) return result;
    if (static_cast<void const*>(&region->getChunkSource()) != snapshot->chunkSource) {
        static std::atomic_bool reported = false;
        if (!reported.exchange(true))
            LeviSchematic::getInstance().getSelf().getLogger().debug(
                "ValidationTint: skipped tessellation at ({}, {}, {}) from a non-world chunk source",
                pos.x,
                pos.y,
                pos.z
            );
        return result;
    }
    auto& written = tessellator.mMeshData->mColors.get();
    for (auto index = start; index < written.size(); ++index) written[index] = blend(written[index], found->second);
    return result;
}

LL_TYPE_INSTANCE_HOOK(
    ValidationTintInWorldHook,
    ll::memory::HookPriority::Normal,
    BlockTessellator,
    &BlockTessellator::tessellateInWorld,
    bool,
    Tessellator&    tessellator,
    Block const&    block,
    BlockPos const& pos,
    bool            useCalcWithCache
) {
    return tessellateTinted(*this, tessellator, pos, [&] { return origin(tessellator, block, pos, useCalcWithCache); });
}

LL_TYPE_INSTANCE_HOOK(
    ValidationTintBlockInWorldHook,
    ll::memory::HookPriority::Normal,
    BlockTessellator,
    &BlockTessellator::tessellateBlockInWorld,
    bool,
    Tessellator&                 tessellator,
    Block const&                 block,
    BlockPos const&              pos,
    std::bitset<6> const         faces,
    AirAndSimpleBlockBits const* airAndSimpleBlocks
) {
    return tessellateTinted(*this, tessellator, pos, [&] {
        return origin(tessellator, block, pos, faces, airAndSimpleBlocks);
    });
}

using TintHooks  = ll::memory::HookRegistrar<ValidationTintInWorldHook, ValidationTintBlockInWorldHook>;
bool gRegistered = false;

bool statusTinted(verifier::VerificationStatus status) {
    return status == verifier::VerificationStatus::PropertyMismatch
        || status == verifier::VerificationStatus::BlockMismatch || status == verifier::VerificationStatus::ExtraBlock;
}

} // namespace

void ValidationTint::markDirty(int dimension, std::unordered_map<uint64_t, ChunkTint> const& changed) const {
    if (changed.empty()) return;
    auto  client   = ll::service::getClientInstance();
    auto* player   = client ? client->getLocalPlayer() : nullptr;
    auto* renderer = client ? client->getLevelRenderer() : nullptr;
    if (!player || !renderer || static_cast<int>(player->getDimensionId()) != dimension) return;
    auto coordinator = renderer->getRenderChunkCoordinator(DimensionType{dimension});
    if (!coordinator) return;
    auto& region = player->getDimensionBlockSource();
    for (auto const& [key, chunk] : changed) {
        auto const     index = util::decodePosKey(key);
        BlockPos const origin{index.x * 16, index.y * 16, index.z * 16};
        coordinator->onAreaChanged(region, origin, BlockPos{origin.x + 15, origin.y + 15, origin.z + 15});
    }
}

void ValidationTint::update(app::PlacementService const& placements, app::Config const& config, int dimension) {
    auto const& verification = placements.verification();
    auto const& state        = verification.overlay();
    auto const& view         = placements.viewState();
    Key const   key{&state, state.revision, state.epoch, view.revision, state.clearing, dimension, config.hull};
    if (mKey == key) return;
    bool const full = !mKey || mKey->overlay != key.overlay || mKey->epoch != key.epoch
                   || mKey->viewRevision != key.viewRevision || mKey->clearing != key.clearing
                   || mKey->dimension != key.dimension || mKey->style != key.style;
    int const oldDimension = mKey ? mKey->dimension : dimension;
    mKey                   = key;

    std::unordered_map<uint64_t, ChunkTint> next;
    std::unordered_map<uint64_t, ChunkTint> changed; // sub-chunks whose tinted cells differ (old dimension first)
    std::unordered_map<uint64_t, ChunkTint> changedOld;
    if (!state.clearing) {
        for (auto const& [chunkKey, chunk] : state.chunks) {
            if (chunkKey.dimensionId != dimension) continue;
            auto previous = mChunks.find(chunkKey.posKey);
            if (!full && previous != mChunks.end() && previous->second.revision == chunk.revision) {
                next.emplace(chunkKey.posKey, std::move(previous->second));
                mChunks.erase(previous);
                continue;
            }
            ChunkTint tint{chunk.revision, {}};
            for (auto const& [posKey, cell] : chunk.cells) {
                if (!statusTinted(cell.status)
                    || !verification
                            .allowsHullStatus(cell.status, config.hull.alwaysShowMissing, config.hull.alwaysShowExtra))
                    continue;
                if (!view.layerRange.containsPosition(util::decodePosKey(posKey))) continue;
                using Status      = verifier::VerificationStatus;
                auto const& color = cell.status == Status::PropertyMismatch ? config.hull.propertyColor
                                  : cell.status == Status::ExtraBlock       ? config.hull.extraColor
                                                                            : config.hull.blockColor;
                tint.colors.emplace(posKey, packColor(color));
            }
            bool const hadPrevious = previous != mChunks.end() && !previous->second.colors.empty();
            bool const same        = hadPrevious ? previous->second.colors == tint.colors : tint.colors.empty();
            if (previous != mChunks.end()) mChunks.erase(previous);
            if (!same) changed.emplace(chunkKey.posKey, ChunkTint{});
            if (!tint.colors.empty()) next.emplace(chunkKey.posKey, std::move(tint));
        }
    }
    for (auto& [chunkKey, chunk] : mChunks) {
        if (chunk.colors.empty()) continue;
        if (oldDimension == dimension) changed.emplace(chunkKey, ChunkTint{});
        else changedOld.emplace(chunkKey, ChunkTint{});
    }
    mChunks = std::move(next);

    auto snapshot       = std::make_shared<TintSnapshot>();
    snapshot->dimension = dimension;
    if (auto client = ll::service::getClientInstance()) {
        if (auto* player = client->getLocalPlayer())
            snapshot->chunkSource = &player->getDimensionBlockSource().getChunkSource();
    }
    for (auto const& [chunkKey, chunk] : mChunks) snapshot->colors.insert(chunk.colors.begin(), chunk.colors.end());
    gSnapshot.store(snapshot->colors.empty() ? nullptr : std::shared_ptr<TintSnapshot const>{std::move(snapshot)});
    markDirty(oldDimension, changedOld);
    markDirty(dimension, changed);
}

void ValidationTint::clear() noexcept {
    gSnapshot.store(nullptr);
    try {
        if (mKey) markDirty(mKey->dimension, mChunks);
    } catch (...) {}
    mChunks.clear();
    mKey.reset();
}

void registerValidationTintHooks() {
    if (gRegistered) return;
    TintHooks::hook();
    gRegistered = true;
}

void unregisterValidationTintHooks() {
    if (!gRegistered) return;
    TintHooks::unhook();
    gSnapshot.store(nullptr);
    gRegistered = false;
}

} // namespace levischematic::render
