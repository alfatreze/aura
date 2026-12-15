#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace aura3ds {

struct MemoryPair {
    std::string stem;
    std::string topPath;
    std::string botPath;
};

/// @brief Scans sdmc:/luma/screenshots for Rosalina *_top.bmp + *_bot.bmp pairs (newest first).
std::vector<MemoryPair> ScanRosalinaScreenshots(const std::string& dirPath = "sdmc:/luma/screenshots");

/// @brief Decodes and downsamples a 24-bit/32-bit uncompressed BMP into RGB565 on demand.
bool DecodeBmp24ToRgb565(const std::string& path, int dstW, int dstH, std::vector<uint16_t>& outPixels);

}  // namespace aura3ds
