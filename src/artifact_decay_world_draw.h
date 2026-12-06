#pragma once

#include "artifact_decay_boundary.h"

#include <d3d9.h>

namespace artifactdecay::boundary {

enum class DrawResult { Skipped, Drawn, RestoreFailed };

// Called only in the verified world pass. Uses the bound scene depth and
// never clears it, writes to it, or changes the bound render targets.
DrawResult draw(IDirect3DDevice9& device, const D3DMATRIX& worldViewProjection,
                const Mesh& mesh) noexcept;

} // namespace artifactdecay::boundary
