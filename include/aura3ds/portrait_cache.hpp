// SPDX-License-Identifier: Apache-2.0
#pragma once
#include "aura/nds_banner.hpp"
#include "aura/portrait.hpp"
#include "aura/profiles.hpp"
#include <array>
#include <vector>

namespace aura3ds {
// The CPU snapshot is bounded at 8 x 2 KiB. Cache misses use the ordinary
// initial badge until the next successful manifest reload.
class PortraitCache {
public:
    struct Entry {
        std::string uid;
        uint8_t slot=0;
        uint64_t key=0;
        std::vector<uint16_t> rgb565;
    };
    void Clear(){
        ++generation;
        for(auto& image:images) image=Entry{};
    }
    void Refresh(const std::string& sdRoot,const aura::ProfilesManifest& manifest){
        Clear();
        for(size_t i=0;i<images.size() && i<manifest.profiles.size();++i){
            const auto& p=manifest.profiles[i];
            if(p.uid8.size()!=8 || !aura::ValidPortraitUid(p.uid8.c_str()))continue;
            const auto path=sdRoot+aura::ProfilePaths::ProfileDir(p.uid8)+"/portrait.bin";
            aura::Portrait decoded;
            if(!aura::LoadPortrait(path.c_str(),p.uid8.c_str(),p.avatarId,decoded))continue;
            auto& image=images[i];
            image.uid=p.uid8;
            image.slot=p.avatarId;
            // Each refresh gets new GPU keys, including replacements that reuse
            // the same avatar slot. Old textures retire through the bounded LRU.
            image.key=0x414c500000000000ULL | (uint64_t(generation)<<3) | i;
            image.rgb565.reserve(aura::kPortraitSide*aura::kPortraitSide);
            for(auto pixel:decoded.pixels)image.rgb565.push_back(aura::Rgb555ToRgb565(pixel));
        }
    }
    const Entry* Find(size_t i,const aura::UserProfile& p) const {
        if(i>=images.size())return nullptr;
        const auto& image=images[i];
        return !image.rgb565.empty() && image.uid==p.uid8 && image.slot==p.avatarId ? &image : nullptr;
    }
private:
    uint32_t generation=0;
    std::array<Entry,8> images{};
};
} // namespace aura3ds
