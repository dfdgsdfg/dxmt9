#pragma once
// @formal-binding: domain=resources lean=Dxmt9Semantics.TexturePolicyPresentSemantics tla=formal/tla/resources/LockScopeRefinement.tla

#include "pipeline/generated/dxmt9_pipeline_policy_tables.generated.hpp"

namespace dxmt9 {

// LockScopeRefinement!ValidateDestination: immutable preflight reserves no
// slot. The destination is checked only after acquiring the queue mutex.
constexpr bool preparedDrawBatchDestinationAvailable(bool stopped, bool arenaActive,
                                                     bool directActive) noexcept {
  return pipeline::generated::preparedDrawBatchDestinationAvailable(stopped, arenaActive,
                                                                    directActive);
}

}  // namespace dxmt9
