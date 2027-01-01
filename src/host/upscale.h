// Smart upscaling (MetalFX temporal, in the family of FSR 2 and DLSS): the 3D picture is drawn at the game's size and made
// up to the screen's from several frames; what the game draws after its effects (the interface) is drawn at the screen's size.
#pragma once
#ifdef FOREST_GRAPHICS
// Smooth motion (FOREST_SMOOTH): between two pictures of the game one more is shown, made from the newer one, its depth and the
// way the camera went, for a small part of what a drawn picture costs. 60 drawn are 120 shown.
#include <cstdint>
#include <d3d9.h>
void UpPresent(D3DPRESENT_PARAMETERS& pp);                                        // before CreateDevice and Reset: the back buffer grows
void UpCreated(IDirect3DDevice9* dev, D3DPRESENT_PARAMETERS& pp, bool ok);        // after them: the game is told its own size
void UpRelease();                                                                 // before a Reset
IDirect3DSurface9* UpTarget(IDirect3DDevice9* dev, uint32_t index, IDirect3DSurface9* s);  // what SetRenderTarget really sets
IDirect3DSurface9* UpDepth(IDirect3DSurface9* s);
void UpDesc(IDirect3DSurface9* s, D3DSURFACE_DESC* d);
bool UpViewport(IDirect3DDevice9* dev, const D3DVIEWPORT9* v);                    // true: set here, larger
bool UpScissor(IDirect3DDevice9* dev, const RECT* r);
void UpClear(IDirect3DDevice9* dev, uint32_t flags);                              // before a Clear
IDirect3DBaseTexture9* UpTexture(IDirect3DDevice9* dev, uint32_t stage, IDirect3DBaseTexture9* t);
const float* UpConstants(uint32_t reg, const float* v, uint32_t n);               // the camera's matrix, moved by a part of a pixel
bool UpCamera(float eye[3], float view[3]);                                         // this frame's, known once the geometry pass is through
void UpFrame();                                                                   // at Present
bool UpSmooth();                                                                  // before UpFrame: it is switched on and this frame shows the world
bool UpMiddle(IDirect3DDevice9* dev, float part, int which = 0);                  // before UpFrame: makes the picture `part` of a frame before this one; two at most
IDirect3DTexture9* UpPicture(int which);                                          // that picture
void UpShow(IDirect3DDevice9* dev);                                               // tests: puts the first into the back buffer
extern int g_smooth;                                                              // tests: `smooth 0`; 2: a screenshot shows the picture in between
extern int g_up_mode;                                                             // tests: `up 0`: plain stretching, 1: MetalFX, 2: MetalFX without jitter, 3: frames gathered by our own pass
#endif
