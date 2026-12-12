// SqvfrHost::compare_regions (mod_api.h): two regions of a game's D3D11 textures compared without stalling its frame.
// Each region is drawn now into a texture of ours (resolved if multisampled, sRGB-decoded if 8-bit, box-filtered to at
// most kMaxSide pixels, B resampled to A's size), copied to staging and read back a few calls later; the measures
// (engine/image_compare.h compare_luminance_levelled) go into one log line. Recorded into a deferred context and executed
// on the game's immediate context with its state restored, our calls passing the context hooks by (a Bypass).
#pragma once

#include <cstdint>

#include "mod_api.h"

namespace simqvfr::mod_api {

inline constexpr int kCompareMaxSide = 512;        // the compared images' longer side at most
inline constexpr int kCompareMaxWaiting = 8;       // compares queued and not yet read back
inline constexpr int kCompareReadAfter = 2;        // polls (frames) before the first read is tried
inline constexpr int kCompareGiveUpAfter = 300;    // polls after which a read not back is dropped (logged)
inline constexpr double kCompareCellTolerance = 0.10;
inline constexpr int kCompareResultsKept = 64;    // compare_result's results kept (all tags), the oldest dropped
inline constexpr int kSaveMaxSide = 1024;         // save_region's images' longer side at most
inline constexpr int kSaveMaxWaiting = 4;         // saves queued and not yet written
inline constexpr int kSaveMaxFiles = 64;          // saves written per process

// The service as the host table gives it. A compare only queues; the reads are tried at the polls (null textureA:
// the reads that came back logged, their number returned), once a frame from the mod.
int32_t compare_regions(void* context, void* textureA, const int32_t rectA[4], void* textureB, const int32_t rectB[4],
                        const char* tag);
// SqvfrHost::compare_result: the oldest result for `tag` (taken), 1; 0 none.
int32_t compare_result(void* context, const char* tag, SqvfrCompareResult* out);
// SqvfrHost::save_region: queued, written as a PNG at a later poll.
int32_t save_region(void* context, void* texture, const int32_t rect[4], const char* tag);
// Everything let go (the hooks' uninstall; the session's end): reads still waiting are logged as dropped.
void compare_regions_release();
// The compared size for a region of w x h: at most kCompareMaxSide on its longer side, its shape kept, at least 1 each way.
void compare_size(int w, int h, int& outW, int& outH);

}  // namespace simqvfr::mod_api
