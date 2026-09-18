// Canonical preset validation: a typed JSON-to-JSON boundary that every
// preset consumer (engine, GUI) can share. canonicalizePreset() validates
// shapes/types/enum membership and fills in every value loadStackFromJson
// would otherwise leave to an implicit per-key default, without
// constructing a single GrainModel — it is pure JSON transformation, so it
// can run on every keystroke without the render/FFTW cost of building the
// actual grain stack.
#pragma once
#include <stdexcept>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

namespace grain {

// Thrown by canonicalizePreset on the first shape/type/enum violation.
// `path` is a JSON-pointer-style location of the offending field, e.g.
// "/grainLayers/2/parameters/shadowColor".
class PresetValidationError : public std::runtime_error {
public:
    PresetValidationError(std::string path, const std::string& message)
        : std::runtime_error(message + " (at " + path + ")"),
          path(std::move(path)) {}
    std::string path;
};

struct CanonicalPreset {
    // Same top-level schema loadStackFromJson consumes ({"name", "base",
    // "grainLayers": [...]}), with every optional field the engine would
    // otherwise default filled in explicitly, legacy point/percentage
    // formats resolved to their single canonical representation, and every
    // enum/blend/input string validated against its known set.
    nlohmann::json json;
    // Non-fatal notes about legacy formats that were accepted and migrated
    // (e.g. a percentage given as 0..100 instead of 0..1). Never contains
    // a silent reinterpretation of an ambiguous value.
    std::vector<std::string> warnings;
};

// Validates and canonicalizes a raw preset JSON document. Throws
// PresetValidationError on the first hard violation. Never constructs a
// GrainModel, never touches FFTW, never renders anything — this function is
// pure JSON-to-JSON, safe to call far more often than a full stack build.
CanonicalPreset canonicalizePreset(const nlohmann::json& root);

} // namespace grain
