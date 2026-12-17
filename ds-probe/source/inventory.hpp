// SPDX-License-Identifier: Apache-2.0
#pragma once
#include "probe.hpp"
#include "aura/nds_banner.hpp"
#include <algorithm>
#include <memory>
#include <new>
#include <string>

namespace probe {
constexpr unsigned required = Twl | SlotDriver | Pico | SdRoot | FatRoot |
    SdFirmware | CartFile | Distinct | Stable;
inline bool canCompare(unsigned flags) { return (flags & required) == required; }

namespace inventory {
constexpr unsigned maxGames = 256, maxEntries = 2048;
constexpr size_t maxPath = 251, block = 4096;
constexpr uint64_t maxSave = 16ULL << 20, budget = 32ULL << 20; // per card
struct Game {
    char path[maxPath+1];
    uint8_t header[0x160];
    bool duplicate;
};
struct Card {
    Game games[maxGames];
    unsigned count, entries, skipped, duplicates;
};
struct Scratch {
    Card sd, cart;
    uint8_t left[block], right[block];
};
struct Result {
    unsigned sd=0, cart=0, matches=0, same=0, different=0;
    unsigned sdOnly=0, cartOnly=0, neither=0, legacy=0;
    unsigned duplicates=0, skipped=0, unreadable=0, overBudget=0;
    bool limited=false, changed=false, cancelled=false, noMemory=false;
    bool partial() const {
        return limited || skipped || duplicates || unreadable || overBudget || legacy;
    }
};
using Cancel = bool (*)();
inline bool sameGame(const Game& a,const Game& b) {
    // Includes game and maker codes, unit type, revision (0x1C) and header CRC.
    return std::memcmp(a.header,b.header,sizeof(a.header))==0;
}
inline bool validHeader(const uint8_t* h,uint64_t size) {
    auto u32le=[h](size_t i)->uint64_t{
        return h[i] | uint32_t(h[i+1])<<8 | uint32_t(h[i+2])<<16 | uint32_t(h[i+3])<<24;
    };
    if (size<512 || (h[18]!=0 && h[18]!=2) ||
        aura::NdsBannerCrc16(h,0x15e)!=(h[0x15e]|h[0x15f]<<8)) return false;
    for(unsigned i=12;i<18;++i)
        if (!(h[i]>='A'&&h[i]<='Z') && !(h[i]>='0'&&h[i]<='9')) return false;
    for(unsigned i:{0x20,0x30})
        if(u32le(i)<512 || !u32le(i+12) || u32le(i)+u32le(i+12)>size) return false;
    return true;
}
inline bool safeEntry(const char* name) {
    if(name[0]=='.' || std::strstr(name,".."))return false;
    for(auto p=name;*p;++p)
        if(static_cast<unsigned char>(*p)<32 || std::strchr(":/\\",*p))return false;
    return true;
}
inline int inspect(const char* path,struct stat& st){
#if defined(ARM9) || defined(__NDS__)
    return stat(path,&st); // FAT volumes have no symlinks.
#else
    return lstat(path,&st);
#endif
}
inline bool gameFile(const std::string& path,Game& row) {
    struct stat st{};
    if(path.size()>maxPath || inspect(path.c_str(),st) || !S_ISREG(st.st_mode) || st.st_size<512)return false;
    FILE* f=std::fopen(path.c_str(),"rb");
    if(!f)return false;
    const auto n=std::fread(row.header,1,sizeof(row.header),f);
    if(std::fclose(f) || n!=sizeof(row.header) || !validHeader(row.header,st.st_size))return false;
    std::memcpy(row.path,path.c_str(),path.size()+1);
    row.duplicate=false;
    return true;
}
inline bool scanDirectory(const std::string& folder,Card& card,Cancel cancel,Result& result) {
    struct stat st{};
    if(inspect(folder.c_str(),st))return errno==ENOENT;
    if(!S_ISDIR(st.st_mode))return false;
    DIR* dir=opendir(folder.c_str());
    if(!dir)return false;
    bool complete=false;
    for(;;){
        if(cancel && cancel()){result.cancelled=true;break;}
        errno=0;
        auto entry=readdir(dir);
        if(!entry){complete=errno==0;break;}
        if(++card.entries>maxEntries)break;
        const char* name=entry->d_name;
        size_t n=std::strlen(name);
        if(n<5 || name[n-4]!='.' || (name[n-3]|32)!='n' || (name[n-2]|32)!='d' ||
           (name[n-1]|32)!='s')continue;
        if(card.count>=maxGames)break;
        Game& row=card.games[card.count];
        if(!safeEntry(name) || !gameFile(folder+"/"+name,row)){++card.skipped;continue;}
        for(unsigned i=0;i<card.count;++i){
            Game& other=card.games[i];
            if(!sameGame(row,other))continue;
            if(!other.duplicate)++card.duplicates;
            other.duplicate=true;
            row.duplicate=true;
        }
        if(row.duplicate)++card.duplicates;
        ++card.count;
    }
    return closedir(dir)==0 && complete;
}
inline bool scanCard(const char* root,Card& card,Cancel cancel,Result& result){
    for(auto folder:{"/roms/nds","/nds"})
        if(!scanDirectory(std::string(root)+folder,card,cancel,result))return false;
    return true;
}

enum class Save { Missing, Readable, Legacy, Invalid };
inline Save saveFile(const Game& game,std::string& path,uint64_t& size) {
    const std::string rom(game.path);
    const auto split=rom.rfind('/')+1;
    path=rom.substr(0,rom.size()-4)+".sav";
    struct stat st{};
    // Never attribute another launcher's file to this player's main slot.
    for(const auto& alt:{rom.substr(0,split)+"saves/"+path.substr(split),
                         rom+".sav",rom.substr(0,rom.size()-4)+".dsv"}){
        if(!inspect(alt.c_str(),st))return Save::Legacy;
        if(errno!=ENOENT)return Save::Invalid;
    }
    for(auto marker:{".new",".part",".bak",".lens-part",".lens-bak"}){
        if(!inspect((path+marker).c_str(),st))return Save::Legacy;
        if(errno!=ENOENT)return Save::Invalid;
    }
    if(inspect(path.c_str(),st)){
        if(errno!=ENOENT)return Save::Invalid;
        for(auto marker:{".sha256",".meta"}){
            if(!inspect((path+marker).c_str(),st))return Save::Legacy;
            if(errno!=ENOENT)return Save::Invalid;
        }
        return Save::Missing;
    }
    if(!S_ISREG(st.st_mode) || st.st_size<=0)return Save::Invalid;
    size=uint64_t(st.st_size);
    return Save::Readable;
}
inline void compareSaves(Scratch& scratch,const Game& sd,const Game& cart,
                         Result& out,uint64_t& left,Cancel cancel){
    std::string a,b;
    uint64_t na=0,nb=0;
    Save sa=saveFile(sd,a,na),sb=saveFile(cart,b,nb);
    if(sa==Save::Invalid || sb==Save::Invalid){++out.unreadable;return;}
    if(sa==Save::Legacy || sb==Save::Legacy){++out.legacy;return;}
    if(sa==Save::Missing && sb==Save::Missing){++out.neither;return;}
    if(na>maxSave || nb>maxSave){++out.overBudget;return;}
    if(sa==Save::Missing){++out.cartOnly;return;}
    if(sb==Save::Missing){++out.sdOnly;return;}
    if(na!=nb){++out.different;return;}
    if(na>left){++out.overBudget;return;}
    FILE* f=std::fopen(a.c_str(),"rb");
    FILE* g=std::fopen(b.c_str(),"rb");
    bool ok=f&&g, equal=true;
    for(uint64_t n=na;ok && n;){
        if(cancel && cancel()){out.cancelled=true;break;}
        const size_t count=std::min<uint64_t>(n,block);
        left-=count;
        ok=std::fread(scratch.left,1,count,f)==count &&
            std::fread(scratch.right,1,count,g)==count;
        if(ok && std::memcmp(scratch.left,scratch.right,count)!=0){equal=false;break;}
        n-=count;
    }
    if(ok && equal && !out.cancelled)
        ok=std::fgetc(f)==EOF && std::fgetc(g)==EOF && !std::ferror(f) && !std::ferror(g);
    if(f && std::fclose(f))ok=false;
    if(g && std::fclose(g))ok=false;
    if(!ok)++out.unreadable;
    else if(equal)++out.same;
    else ++out.different;
}

inline Result compare(unsigned flags,const Sample& expected,Cancel cancel=nullptr){
    Result out;
    auto stable=[&]{
        if(!canCompare(flags))return false;
        Sample check=sample(true);
        return expected.matches(check) && canCompare(evaluate(flags&(Bridge|Twl|SlotDriver|Pico),expected,check));
    };
    if(!stable()){out.changed=true;return out;}
    std::unique_ptr<Scratch> scratch(new(std::nothrow) Scratch{});
    if(!scratch){out.noMemory=true;return out;}
    auto& sd=scratch->sd;
    auto& cart=scratch->cart;
    // A truncated directory can conceal a duplicate. Withhold all comparisons.
    if(!scanCard("sd:",sd,cancel,out) || !scanCard("fat:",cart,cancel,out))
        out.limited=true;
    out.sd=sd.count;
    out.cart=cart.count;
    out.duplicates=sd.duplicates+cart.duplicates;
    out.skipped=sd.skipped+cart.skipped;
    uint64_t left=budget;
    for(unsigned i=0;!out.limited&&!out.cancelled&&i<sd.count;++i){
        if(cancel && cancel()){out.cancelled=true;break;}
        const auto& a=sd.games[i];
        if(a.duplicate)continue;
        for(unsigned j=0;j<cart.count;++j){
            const auto& b=cart.games[j];
            if(b.duplicate || !sameGame(a,b))continue;
            ++out.matches;
            compareSaves(*scratch,a,b,out,left,cancel);
            break;
        }
    }
    if(!stable()){out=Result{};out.changed=true;}
    if(out.cancelled){out=Result{};out.cancelled=true;}
    return out;
}
} // namespace inventory
} // namespace probe
