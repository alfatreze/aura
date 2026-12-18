// Independent OpenSSL-backed host fixture for the actual receiver state machine.
// Always invoke from a temporary synthetic SD root.
#define AURA_SECURE_HOST 1
#include "../source/secure_air.cpp"
#include <csignal>
#include <cassert>
#include <filesystem>
#include <fstream>
#include "aura3ds/portrait_cache.hpp"

// Exercise real encrypted records over local socket pairs in a disposable SD
// directory. The cross-language fixture below separately covers key exchange.
static void testFiles() {
    using namespace aura3ds;
    namespace fs = std::filesystem;
    AirInbox inbox;
    std::atomic<bool> stop{false};
    auto transfer = [&](PushKind kind, View name, const Bytes& payload, int ready, int code,
                        bool badHash = false, bool drop = false) {
        int fds[2];
        assert(!socketpair(AF_UNIX,SOCK_STREAM,0,fds));
        Session console(fds[0],stop,clockMs()+5000,2,inbox);
        Session client(fds[1],stop,clockMs()+5000,2,inbox);
        client.sendKey.key.fill(1);
        console.receiveKey.key.fill(1);
        client.receiveKey.key.fill(2);
        console.sendKey.key.fill(2);
        Sha256 hash;
        hash.Update(payload.data(),payload.size());
        const auto digest=hash.Final();
        Bytes request(42);
        request[0]=10;
        request[1]=static_cast<uint8_t>(kind);
        put(&request[2],payload.size(),8);
        std::copy(digest.begin(),digest.end(),request.begin()+10);
        if(badHash)request[10]^=1;
        request.insert(request.end(),name.begin(),name.end());
        std::thread worker([&] { assert(console.process()!=drop); });
        assert(client.transmit(request.data(),request.size()));
        assert(client.read()==1 && client.frame[4]==ready);
        if(!ready){
            if(drop)shutdown(fds[1],SHUT_WR);
            else {
                for(size_t i=0;i<payload.size();i+=chunk)
                    assert(client.transmit(payload.data()+i,std::min<size_t>(chunk,payload.size()-i)));
                assert(client.read()==(code?1u:33u) && client.frame[4]==code);
                if(!code)assert(std::equal(digest.begin(),digest.end(),client.frame.begin()+5));
            }
        }
        worker.join();
        close(fds[0]);
        close(fds[1]);
    };
    Bytes invalidPackage(1536);
    transfer(PushKind::AuraUpdate,"Other.aup",invalidPackage,1,0);
    transfer(PushKind::AuraUpdate,"Aura.aup",invalidPackage,0,5);
    assert(!inbox.updateReady && !fs::exists("_aura/update/air.aup"));
    if (const char* path=std::getenv("AURA_SIGNED_FIXTURE")) {
        std::ifstream input(path,std::ios::binary);
        Bytes package((std::istreambuf_iterator<char>(input)),std::istreambuf_iterator<char>());
        assert(package.size()>1024);
        package.back()^=1;
        transfer(PushKind::AuraUpdate,"Aura.aup",package,0,5);
        assert(!inbox.updateReady && !fs::exists("_aura/update/air.aup"));
        const std::string slot=root+"_aura/update/air.aup";
        std::ofstream(slot,std::ios::binary).write(reinterpret_cast<const char*>(package.data()),package.size());
        assert(damagedAirUpdate(slot));
        std::ofstream(slot+".lens-part")<<"orphan";
        transfer(PushKind::AuraUpdate,"Aura.aup",package,0,5);
        assert(damagedAirUpdate(slot)&&!inbox.updateReady);
        package.back()^=1;
        std::ofstream(slot+".bak")<<"keep";
        transfer(PushKind::AuraUpdate,"Aura.aup",package,3,0);
        assert(fs::file_size(slot+".bak")==4);
        fs::remove(slot+".bak");
        transfer(PushKind::AuraUpdate,"Aura.aup",package,0,0,false,true);
        assert(damagedAirUpdate(slot)&&!inbox.updateReady);
        transfer(PushKind::AuraUpdate,"Aura.aup",package,0,0);
        assert(inbox.updateReady && fs::file_size(slot)==package.size()&&!damagedAirUpdate(slot));
        assert(fs::file_size(slot+".lens-part")==6);
        transfer(PushKind::AuraUpdate,"Aura.aup",package,3,0);
        puts("Signed Air Sync update, payload substitution, interruption and replay checks passed");
    }
    Bytes theme{'{','}'};
    transfer(PushKind::ThemeJson,"../red.json",theme,1,0);
    transfer(PushKind::ThemeJson,"Red.nds",theme,1,0);
    transfer(PushKind::ThemeJson,"Red.json",theme,0,5,true);
    transfer(PushKind::ThemeJson,"Red.json",theme,0,0,false,true);
    assert(!fs::exists("_aura/themes/Red/theme.json.lens-part"));
    transfer(PushKind::ThemeJson,"Red.json",theme,0,0);
    transfer(PushKind::ThemeJson,"Red.json",theme,3,0);
    assert(fs::file_size("_aura/themes/Red/theme.json")==theme.size());
    transfer(PushKind::NdsRom,"bad.nds",Bytes(1024),0,5);
    assert(!fs::exists("roms/nds/bad.nds"));
    Bytes overlap(1024);
    for(auto at:{0x20,0x30}){overlap[at+1]=2;overlap[at+12]=16;}
    overlap[0x21]=1;
    overlap[0x20]=0x60; // Offset 352 overlaps the header Aura checks before launch.
    const auto crc=aura::NdsBannerCrc16(overlap.data(),0x15e);
    overlap[0x15e]=crc&255;overlap[0x15f]=crc>>8;
    transfer(PushKind::NdsRom,"overlap.nds",overlap,0,5);
    assert(!fs::exists("roms/nds/overlap.nds"));
    Bytes cia(0x3000);
    cia[0]=0x20;cia[1]=0x20;cia[8]=64;cia[12]=64;
    cia[16]=0x34;cia[17]=0xb;cia[24]=128;
    const size_t tmd=0x20c0;
    cia[tmd+0x1df]=1;
    put(&cia[tmd+0xb0c],128,8);
    put(&cia[tmd+0x18c],0x0004001000000123ULL,8);
    transfer(PushKind::Cia,"System.cia",cia,0,5);
    assert(!fs::exists("cias/System.cia")&&inbox.installers.empty());
    put(&cia[tmd+0x18c],0x0004000000000123ULL,8);
    transfer(PushKind::Cia,"Sample.cia",cia,0,0);
    assert(fs::file_size("cias/Sample.cia")==cia.size());
    assert(inbox.installers.size()==1 && inbox.installers.front().file.titleId==0x0004000000000123ULL);
    Bytes bmp(54+4*4*3);
    bmp[0]='B';bmp[1]='M';bmp[10]=54;bmp[14]=40;bmp[18]=4;bmp[22]=4;bmp[26]=1;bmp[28]=24;
    transfer(PushKind::CoverBmp,"Art.bmp",bmp,0,0);
    assert(fs::exists("_aura/covers/nds/Art.bmp"));
    transfer(PushKind::EffectSprite,"red__petal.bmp",bmp,0,0);
    assert(!fs::exists("_aura/effects/red"));
    std::string effect=R"({"schemaVersion":1,"id":"red","name":"Red","targets":["n3ds","o3ds"],
        "layers":[{"kind":"particles","shape":"sprite","sprite":"petal.bmp","tiers":{"n3ds":{"count":4}}}]})";
    transfer(PushKind::EffectJson,"red.json",Bytes(effect.begin(),effect.end()),0,0);
    assert(fs::exists("_aura/effects/red/petal.bmp")&&inbox.reloadEffects);
    transfer(PushKind::EffectSprite,"red__petal.bmp",bmp,3,0);
    transfer(PushKind::EffectSprite,"blue__petal.bmp",bmp,0,0);
    const auto abandoned=inbox.fxDir;
    inbox.ClearStaging();
    assert(!fs::exists(abandoned));
    assert(!inbox.Decide(inbox.ticket,true,false));
    assert(!fs::exists("../red.json"));
}

static void testPortraits(){
    using namespace aura3ds;
    namespace fs=std::filesystem;
    const std::string live="_aura/p/owner001/portrait.bin", staged=live+".lens-part";
    assert(allow(live,false,true) && allow(staged,false,true) && allow(live+".lens-bak",false,true));
    for(auto invalid:{live+".bak",live+".tmp",live+".lens-part.lens-part",
        std::string("_aura/p/../portrait.bin"),std::string("_aura/p/short/portrait.bin")})
        assert(!allow(invalid,false,true) && !allow(invalid,false,false));
    aura::ProfilesManifest manifest;
    manifest.profiles={aura::DefaultOwnerProfile()};
    auto& owner=manifest.profiles[0];
    owner.avatarId=3;
    manifest.activeUid=owner.uid8;
    const auto writeManifest=[&]{
        const auto json=aura::SerializeProfilesManifestJson(manifest);
        fs::create_directories("_aura/profiles");
        assert(aura_atomic_write_bytes("_aura/profiles/profiles.json",json.data(),json.size()));
    };
    writeManifest();
    Bytes data(aura::kPortraitBytes,0);
    std::memcpy(data.data(),"ALP1owner001",12);
    data[12]=3;
    data[13]=255;
    for(size_t i=16;i<2064;i+=2){data[i]=31;data[i+1]=128;}
    auto sign=[&]{
        const auto crc=aura::PortraitCrc32(data.data(),2064);
        for(unsigned i=0;i<4;++i)data[2064+i]=uint8_t(crc>>(8*i));
    };
    sign();
    int fds[2];
    assert(!socketpair(AF_UNIX,SOCK_STREAM,0,fds));
    AirInbox inbox;
    std::atomic<bool> stop{false};
    Session console(fds[0],stop,clockMs()+5000,2,inbox);
    Session client(fds[1],stop,clockMs()+5000,2,inbox);
    client.sendKey.key.fill(1);
    console.receiveKey.key.fill(1);
    client.receiveKey.key.fill(2);
    console.sendKey.key.fill(2);
    auto expect=[&](uint8_t status){assert(client.read()==1 && client.frame[4]==status);};
    auto send=[&](uint8_t status){
        assert(client.transmit(data.data(),data.size()));
        assert(console.stage(staged,data.size()));
        expect(0);
        expect(status);
    };
    assert(console.stage(staged,2067));expect(1);
    assert(console.stage(staged,2069));expect(1);
    data[17]=0;
    send(1);
    assert(!fs::exists(staged));
    data[17]=128;
    data[12]=4;
    sign();send(1);
    data[12]=3;
    sign();send(0);
    owner.avatarId=4;
    writeManifest();
    assert(console.move(staged,live));expect(1);
    owner.avatarId=3;
    writeManifest();
    assert(console.move(staged,live));expect(0);
    PortraitCache cache;
    cache.Refresh(".",manifest);
    const auto* portrait=cache.Find(0,owner);
    assert(portrait && portrait->rgb565.front()==0xf800);
    const uint64_t oldKey=portrait->key;
    assert(console.move(live,live+".lens-bak"));expect(0);
    data[16]=0;
    data[17]=0xfc;
    sign();send(0);
    assert(console.move(staged,live));expect(0);
    cache.Refresh(".",manifest);
    portrait=cache.Find(0,owner);
    assert(portrait && portrait->key!=oldKey && portrait->rgb565.front()==31);
    owner.avatarId=2;
    assert(!cache.Find(0,owner));
    owner.avatarId=3;
    fs::resize_file(live,2069);
    cache.Refresh(".",manifest);
    assert(!cache.Find(0,owner));
    close(fds[0]);
    close(fds[1]);
}

int main(int argc,char** argv) {
    using namespace aura3ds;
    signal(SIGPIPE,SIG_IGN);
    if (!regular("./.fixture"))return 1;
    if(argc==2 && View(argv[1])=="--test-files"){
        alarm(20);
        testFiles();
        testPortraits();
        std::puts("Encrypted file transfer and rollback checks passed");
        return 0;
    }
    Key key{};
    for (unsigned i=0;i<key.size();++i)key[i]=i;
    int fd=socket(AF_INET,SOCK_STREAM,0);
    sockaddr_in local{};local.sin_family=AF_INET;
    local.sin_addr.s_addr=htonl(INADDR_LOOPBACK);
    socklen_t len=sizeof(local);
    if(fd<0||bind(fd,reinterpret_cast<sockaddr*>(&local),len)||listen(fd,1)||
       getsockname(fd,reinterpret_cast<sockaddr*>(&local),&len))return 2;
    std::printf("%d %s\n",ntohs(local.sin_port),PairingText(key).c_str());
    std::fflush(stdout);
    alarm(45);
    std::atomic<bool> stop{false};
    AirInbox inbox;
    for(int i=0;i<6;++i){
        int peer=accept(fd,nullptr,nullptr);
        if(peer<0)return 3;
        Session(peer,stop,clockMs()+30000,2,inbox).run(key);
        close(peer);
    }
    close(fd);
    return 0;
}
