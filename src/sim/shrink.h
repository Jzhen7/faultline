#pragma once
#include "checker/invariants.h"
#include "sim/run_spec.h"

namespace faultline {

// Removes faults, time and network trouble while the same kind of failure still happens. The
// given run must already fail with `kind`.
RunSpec shrink(RunSpec spec, ViolationKind kind);

}  // namespace faultline
