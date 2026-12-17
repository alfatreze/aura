// SPDX-License-Identifier: Apache-2.0
#include "../ds-probe/source/inventory.hpp"
#include <cassert>
#include <filesystem>
#include <fstream>
#include <map>
#include <unistd.h>

namespace fs=std::filesystem;
using namespace probe;
using namespace probe::inventory;

static void put(const fs::path& path,const std::string& data){
    fs::create_directories(path.parent_path());
    std::ofstream out(path,std::ios::binary);
    out.write(data.data(),data.size());
    assert(out.good());
}

static std::string game(char id,int revision=0){
    std::string data(1024,0);
    data.replace(12,6,"ABCE01");
    data[12]=id;
    data[0x1c]=static_cast<char>(revision);
    for(unsigned pos:{0x20,0x30}){
        data[pos+1]=2;
        data[pos+12]=16;
    }
    const auto crc=aura::NdsBannerCrc16(reinterpret_cast<const uint8_t*>(data.data()),0x15e);
    data[0x15e]=crc&255;
    data[0x15f]=crc>>8;
    return data;
}

static auto files(){
    std::map<fs::path,std::string> tree;
    for(const auto& entry:fs::recursive_directory_iterator(".")){
        if(entry.is_regular_file()){
            std::ifstream in(entry.path(),std::ios::binary);
            tree[entry.path()]=std::string(std::istreambuf_iterator<char>(in),{});
        }
    }
    return tree;
}

int main(){
    const auto cwd=fs::current_path();
    char work[]="tests/build/dual-card-XXXXXX";
    if(!mkdtemp(work))return 1;
    fs::current_path(work);
    put("sd:/boot.firm","FIRM"+std::string(64,'x'));
    put("fat:/_pico/picoLoader7.bin",std::string(64,'y'));
    const auto first=sample(true);
    const auto flags=evaluate(Twl|SlotDriver|Pico,first,sample(true));
    assert(canCompare(flags) && canCompare(flags|Bridge));
    for(auto bit:{Twl,SlotDriver,Pico,SdRoot,FatRoot,SdFirmware,CartFile,Distinct,Stable}){
        assert(!canCompare(flags&~bit));
        assert(compare(flags&~bit,first).changed);
    }
    put("fat:/boot.firm","FIRM"+std::string(64,'x'));
    assert(compare(flags,first).changed);
    fs::remove("fat:/boot.firm");
    for(char id='A';id<='J';++id){
        put(std::string("sd:/roms/nds/")+id+".nds",game(id));
        put(std::string("fat:/nds/other-")+id+".NDS",game(id,id=='I'?2:0));
    }
    put("sd:/roms/nds/A.sav","same");
    put("fat:/nds/other-A.sav","same");
    put("sd:/roms/nds/B.sav",std::string(4100,'X')+"0");
    put("fat:/nds/other-B.sav",std::string(4100,'X')+"1");
    put("sd:/roms/nds/C.sav","a");
    put("fat:/nds/other-C.sav","bb");
    put("sd:/roms/nds/D.sav","left");
    put("fat:/nds/other-E.sav","right");
    put("sd:/_aura/p/guest001/nds/F.sav","guest");
    put("sd:/roms/nds/F.sav1","extra");
    put("sd:/roms/nds/saves/G.sav","legacy");
    put("sd:/roms/nds/H.sav.bak","recovery");
    put("sd:/nds/copy.nds",game('J'));
    put("fat:/nds/invalid.nds","invalid");
    const auto initial=files();
    auto result=compare(flags,first);
    assert(result.sd==11 && result.cart==10 && result.matches==8);
    assert(result.same==1 && result.different==2 && result.legacy==2);
    assert(result.sdOnly==1 && result.cartOnly==1 && result.neither==1);
    assert(result.skipped==1 && result.duplicates==2 && result.partial());
    assert(files()==initial);
    assert(compare(flags,first,[]{return true;}).cancelled);
    auto changed=compare(flags,first,[]{
        if(fs::exists("fat:/_pico/picoLoader7.bin"))fs::remove("fat:/_pico/picoLoader7.bin");
        return false;
    });
    assert(changed.changed && !changed.matches && !changed.same);
    put("fat:/_pico/picoLoader7.bin",std::string(64,'y'));
    fs::resize_file("sd:/roms/nds/A.sav",maxSave+1);
    assert(compare(flags,first).overBudget==1);
    for(unsigned i=0;i<maxGames;++i)
        put("sd:/nds/test"+std::to_string(i)+".nds",game('X',i));
    result=compare(flags,first);
    assert(result.limited && !result.matches && !result.same);
    fs::current_path(cwd);
    fs::remove_all(work);
    std::puts("Dual-card inventory checks passed");
}
