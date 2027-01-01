// Far models with fewer triangles, see thin.h. Render thread, except ThinForget.
#pragma once
#include <d3d9.h>
#include <atomic>
namespace native {
// Stands in for DrawIndexedPrimitive of a triangle list. wide/high: the target's size; shadow: into a shadow map.
HRESULT ThinDraw(IDirect3DDevice9* dev, INT base, UINT min_index, UINT vertices, UINT start, UINT prims, UINT wide, UINT high, bool shadow);
void ThinForget(void* buffer);  // the game writes into it: what was made from it is no longer true
void ThinFrame(IDirect3DDevice9* dev);  // between two frames
extern std::atomic<int> g_thin;  // 0 off; `thin N` in input_now, FOREST_THIN
}
