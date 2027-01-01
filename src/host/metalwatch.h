// What Metal itself knows about the frames: how long the GPU really worked and when each picture came on the screen.
#pragma once
#include <string>
void WatchMetal();          // once, before the first frame
std::string MetalReport();  // since the last call, one line
double GpuBusyMs();         // of a frame, over the last second or so
void GpuTotals(double* busy_ms, double* frames);  // since the start
extern int g_list_passes;  // `passes`: the next frames' encoders, one line each
void HoldPictures(double seconds);  // every picture stays on the screen at least that long (0: as they come)
void ExtraPicture();                // the next one is no frame of the game but one in between: not counted as a frame
unsigned ExtraPictures();
double OddShare();                  // of the latest pictures, how many stayed an odd number of 120ths: none on a screen held to 60 Hz
unsigned HeldPictures();            // how many were presented that way
