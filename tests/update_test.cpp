#include "aura3ds/update.hpp"
#include <cassert>
#include <filesystem>
#include <fstream>
#include <iostream>
using namespace aura3ds::update;
int main(int argc,char** argv) {
    assert(argc==2);
    const auto bytes=std::filesystem::file_size(argv[1]);
    Package p;
    assert(inspect(argv[1],p) && p.size+512==bytes && p.build>0);
    assert(extract(p,"test.cia"));
    std::filesystem::create_directories(dir);
    std::filesystem::copy_file(argv[1],sources[0]);
    Package selection;
    bool invalid=false;
    assert(newest(p.build-1,selection,invalid) && !invalid && selection.digest==p.digest);
    assert(!newest(p.build,selection,invalid) && !invalid);
    assert(!newest(p.build+1,selection,invalid) && !invalid);
    for (size_t offset:{size_t(0),size_t(16),size_t(88),size_t(273),size_t(bytes-1)}) {
        std::filesystem::copy_file(argv[1],sources[1],std::filesystem::copy_options::overwrite_existing);
        std::fstream f(sources[1],std::ios::in|std::ios::out|std::ios::binary);
        f.seekg(offset); int ch=f.get(); f.seekp(offset); f.put(char(ch^1)); f.close();
        Package changed;
        if (offset<512) assert(!inspect(sources[1],changed));
        else assert(inspect(sources[1],changed) && !extract(changed,"test.cia"));
    }
    std::filesystem::resize_file(sources[1],bytes-1);
    assert(!inspect(sources[1],selection));
    assert(newest(0,selection,invalid) && invalid && selection.path==sources[0]);
    std::cout<<"Signed update, CIA metadata, corruption, truncation and downgrade checks passed.\n";
}
