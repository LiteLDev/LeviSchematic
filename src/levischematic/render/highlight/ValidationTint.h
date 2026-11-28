#pragma once

#include "levischematic/workspace/config/Config.h"

#include <cstdint>
#include <memory>
#include <optional>
#include <unordered_map>

namespace levischematic::app {
class PlacementService;
}

namespace levischematic::render {

class ValidationTint {
public:
    void update(app::PlacementService const&, app::Config const&, int dimension);
    void clear() noexcept;

private:
    struct ChunkTint {
        uint64_t                               revision = 0;
        std::unordered_map<uint64_t, uint32_t> colors;
    };
    struct Key {
        void const*       overlay      = nullptr;
        uint64_t          revision     = 0;
        uint64_t          epoch        = 0;
        uint64_t          viewRevision = 0;
        bool              clearing     = false;
        int               dimension    = 0;
        app::Config::Hull style;
        bool              operator==(Key const&) const = default;
    };
    void markDirty(int dimension, std::unordered_map<uint64_t, ChunkTint> const& before) const;

    std::optional<Key>                      mKey;
    std::unordered_map<uint64_t, ChunkTint> mChunks;
};

void registerValidationTintHooks();
void unregisterValidationTintHooks();

} // namespace levischematic::render
