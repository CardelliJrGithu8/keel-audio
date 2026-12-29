#pragma once

#include <keel/base/result.hpp>
#include <keel/mod/matrix.hpp>
#include <keel/params/table.hpp>

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

// The matrix's editing facet (docs/MODULATION.md §6; docs/ARCHITECTURE.md lists it as what
// `ui/bind` binds to): everything an editor panel needs to show and change a Matrix without
// knowing the product. Sources by name, kind and polarity; destinations, the table's Modulatable
// parameters, by name and group; connections as rows of text; edits that land in the matrix; and
// commit(), which runs the product's hook (compile, publish, mark the state dirty) after a batch
// of edits. An Mseg source's points, markers and release mode are edited here too, with the
// matrix's validation kept at every step (M31). Threads: Control (the UI thread); the product's
// hook publishes to the realtime side.

namespace keel::mod {

class MatrixSurface {
public:
    /// The product's commit: compiles and publishes the matrix (a product keeps its own
    /// runtime) and marks its state dirty; the status is what the panel reports.
    using CommitHook = std::function<base::Status()>;

    struct SourceRow {
        std::uint32_t index = 0;
        std::string name;
        std::string kind;   ///< "LFO", "Envelope", ...
        bool bipolar = false;
        Scope scope = Scope::Global;
    };
    struct DestinationRow {
        std::uint32_t param = 0; ///< index in the table
        std::string name;
        std::string group;
    };
    struct ConnectionRow {
        std::uint32_t index = 0; ///< index in the matrix's connections
        std::string source;
        std::string destination;
        std::string depth;   ///< "+35 %"
        std::string detail;  ///< polarity, curve, smoothing, "off"
        bool enabled = true;
    };

    MatrixSurface(Matrix& matrix, const params::Table& table, CommitHook commit);

    [[nodiscard]] std::vector<SourceRow> sources() const;
    /// The Modulatable parameters, in table order.
    [[nodiscard]] std::vector<DestinationRow> destinations() const;
    [[nodiscard]] std::vector<ConnectionRow> connections() const;
    [[nodiscard]] ConnectionRow connectionRow(std::uint32_t index) const;

    // ---- edits (the matrix changes at once; commit() publishes) ----------------------------------
    /// Adds a connection from a source to a Modulatable parameter at `depth`; the new index.
    [[nodiscard]] base::Result<std::uint32_t> connect(std::uint32_t source, std::uint32_t param, float depth = 0.5f);
    bool disconnect(std::uint32_t connection);
    /// Depth in -1..1 (clamped).
    bool setDepth(std::uint32_t connection, float depth);
    bool setPolarity(std::uint32_t connection, Polarity polarity);
    bool setCurve(std::uint32_t connection, Curve curve);
    /// Smoothing in milliseconds (non-negative; NaN refused).
    bool setSmoothing(std::uint32_t connection, float ms);
    bool setEnabled(std::uint32_t connection, bool enabled);
    [[nodiscard]] const Connection* connection(std::uint32_t index) const noexcept;

    // ---- Mseg sources (the editor's edits; docs/MODULATION.md §6) ----------------------------------
    /// The spec of an Mseg source; null for another kind or a bad index.
    [[nodiscard]] const SourceSpec* mseg(std::uint32_t source) const noexcept;
    /// Moves a point: the time is held between its neighbours (the first point stays at 0), the
    /// level in 0..1, the bend in -1..1; refused for a bad index or a NaN.
    bool setMsegPoint(std::uint32_t source, std::uint32_t point, float time, float level, float bend);
    /// Adds a point at `time` (0 or later), inserted in time order after any point at that time,
    /// the sustain and loop markers following their points; its index. Refused at kMaxMsegPoints.
    [[nodiscard]] base::Result<std::uint32_t> addMsegPoint(std::uint32_t source, float time, float level, float bend = 0.0f);
    /// Removes a point: not the first (it anchors the start) and not below two points; a marker on
    /// the point is cleared (the loop as a whole), markers after it move down.
    bool removeMsegPoint(std::uint32_t source, std::uint32_t point);
    /// The sustain point by index, or -1 for none.
    bool setMsegSustain(std::uint32_t source, std::int32_t point);
    /// The loop from `start` to `end` (start < end), or -1 and -1 for none.
    bool setMsegLoop(std::uint32_t source, std::int32_t start, std::int32_t end);
    bool setMsegReleaseFromLevel(std::uint32_t source, bool fromLevel);

    // ---- MIDI learn (docs/MODULATION.md §6) ------------------------------------------------------
    /// Where a moved controller comes from. Only the product owns a Runtime, so it supplies this
    /// exactly as it supplies the commit hook: fill `number` and return true when a controller has
    /// moved since the last call, false otherwise. `mod::Runtime::movedController` is what a
    /// product built on the runtime hands over.
    using ControllerWatch = std::function<bool(std::uint32_t& number)>;
    void setControllerWatch(ControllerWatch watch);

    /// Starts listening for a controller to bind to `param`, a Modulatable parameter. The next
    /// controller a person moves becomes a Controller source (an existing one for that controller
    /// is reused) connected to `param` at `depth`, and the product's commit hook runs. Refused
    /// without a watch, or for a parameter that cannot be modulated.
    [[nodiscard]] base::Status beginLearn(std::uint32_t param, float depth = 0.5f);
    void cancelLearn() noexcept;
    [[nodiscard]] bool learning() const noexcept { return learning_; }
    /// The parameter being learnt, meaningless when not learning.
    [[nodiscard]] std::uint32_t learnTarget() const noexcept { return learnParam_; }
    /// Asks the watch whether a controller has moved and, if one has, makes the connection. Call it
    /// where an editor already polls. Returns the new connection's index when one was made.
    [[nodiscard]] std::optional<std::uint32_t> pollLearn();
    /// The name a learnt controller's source is given: "CC 74", "After-touch", "Pitch bend".
    [[nodiscard]] static std::string controllerName(std::uint32_t number);

    /// Runs the product's hook; counted whatever the result.
    [[nodiscard]] base::Status commit();
    [[nodiscard]] std::uint64_t commits() const noexcept { return commits_; }
    [[nodiscard]] Matrix& matrix() noexcept { return *matrix_; }
    [[nodiscard]] const Matrix& matrix() const noexcept { return *matrix_; }
    [[nodiscard]] const params::Table& table() const noexcept { return *table_; }

    // ---- text ------------------------------------------------------------------------------------
    [[nodiscard]] static std::string formatDepth(float depth);
    [[nodiscard]] static const char* kindName(SourceKind kind) noexcept;
    [[nodiscard]] static const char* polarityName(Polarity polarity) noexcept;
    [[nodiscard]] static const char* curveName(Curve curve) noexcept;
    /// The next curve in the panel's cycle: Linear, Squared, Cubed, Linear.
    [[nodiscard]] static Curve nextCurve(Curve curve) noexcept;

private:
    [[nodiscard]] SourceSpec* msegSpec(std::uint32_t source) noexcept;
    [[nodiscard]] std::string sourceName(std::uint32_t source) const;
    [[nodiscard]] std::string destinationName(std::uint32_t param) const;

    Matrix* matrix_;
    const params::Table* table_;
    CommitHook commit_;
    ControllerWatch watch_;
    std::uint64_t commits_ = 0;
    std::uint32_t learnParam_ = 0;
    float learnDepth_ = 0.5f;
    bool learning_ = false;
};

} // namespace keel::mod
