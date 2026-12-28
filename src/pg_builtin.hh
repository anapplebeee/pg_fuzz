/// @file
/// @brief PostgreSQL built-in target picker and directed call productions.
///
/// The built-in inventory is shared by all generators; this module owns the
/// PostgreSQL execution policy (safe typed arguments, result assertions and
/// fair target rotation) so target-directed coverage is not Oracle-only.

#ifndef PG_BUILTIN_HH
#define PG_BUILTIN_HH

#include <memory>

#include "builtin_catalog.hh"

struct prod;
struct scope;

namespace pg_builtin {

/// Pick a targetable PostgreSQL built-in target matching kind_mask using the
/// shared fair rotator.
const builtin_catalog::target *pick(struct scope *s, int kind_mask);

/// True when at least one targetable PostgreSQL built-in has a kind in
/// kind_mask.
bool available(struct scope *s, int kind_mask);

/// Build a production invoking exactly one PostgreSQL built-in target and
/// asserting its result shape/determinism.  typical_inputs keeps arguments in
/// friendly input domains for deterministic function sweeps.
std::shared_ptr<prod> make_target_production(
    struct scope *s, const builtin_catalog::target &target,
    bool typical_inputs = false);

} // namespace pg_builtin

#endif