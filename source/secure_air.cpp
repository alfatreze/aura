#include "aura3ds/update.hpp"
// Aura Secure Air Sync v1. This receiver only runs while the opt-in screen
// is visible. Key material is independent of the legacy short Push code.
#include "aura3ds/secure_air.hpp"
#include "aura3ds/homebrew_link.hpp"
#include "aura3ds/backup_link.hpp"
#include "aura/aura_atomic_fs.h"
#include "aura/nds_banner.hpp"
#include "aura/portrait.hpp"
#include "aura/profiles.hpp"
#include <algorithm>
#include <array>
#include <cerrno>
#include <cstring>
#include <cstdio>
#include <fcntl.h>
#include <dirent.h>
#include <memory>
#include <string_view>
#include <vector>
#include <sys/stat.h>
#include <sys/socket.h>
#include <arpa/inet.h>
#include <netinet/in.h>
#include <unistd.h>
#ifdef __3DS__
#include <mbedtls/hkdf.h>
#include <mbedtls/chachapoly.h>
#include <mbedtls/platform_util.h>
#elif defined(AURA_SECURE_HOST)
#include <openssl/evp.h>
#include <openssl/kdf.h>
#include <openssl/rand.h>
#include <chrono>
#include <thread>
#else
#error This file requires libctru or the standalone secure link test build
#endif

namespace aura3ds {
std::string PairingText(const std::array<uint8_t,16>& key) {
    constexpr char alphabet[] = "0123456789ABCDEFGHJKMNPQRSTVWXYZ";
    std::string out;
    out.reserve(31);
    for (unsigned i=0;i<26;++i) {
        if (i && i%5==0 && i<25) out+=' ';
        unsigned v=0;
        for (unsigned j=i*5;j<i*5+5;++j)
            v=(v<<1) | (j<128 ? ((key[j/8]>>(7-j%8))&1) : 0);
        out+=alphabet[v];
    }
    return out;
}
namespace {
using Bytes = std::vector<uint8_t>;
using View = std::string_view;
using Key = std::array<uint8_t,16>;
constexpr unsigned chunk = 16384;
constexpr uint64_t maxFile = 128ULL<<20;
constexpr View part=".lens-part", backup=".lens-bak";
constexpr char magic[] = "ASL1";
#ifdef __3DS__
const std::string root="sdmc:/";
uint64_t clockMs(){return osGetTime();}
void pauseIO(){svcSleepThread(2000000);}
void erase(void* p,size_t n){mbedtls_platform_zeroize(p,n);}
bool randomBytes(uint8_t* out,size_t n){
    if (R_FAILED(sslcInit(0))) return false;
    bool ok=R_SUCCEEDED(sslcGenerateRandomData(out,n));
    sslcExit();
    return ok;
}
bool available(uint64_t& space){
    FS_ArchiveResource r{};
    if (R_FAILED(FSUSER_GetArchiveResource(&r,SYSTEM_MEDIATYPE_SD))) return false;
    space=uint64_t(r.freeClusters)*r.clusterSize;
    return true;
}
#else
const std::string root="./";
uint64_t clockMs(){return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();}
void pauseIO(){std::this_thread::sleep_for(std::chrono::milliseconds(2));}
void erase(void* p,size_t n){OPENSSL_cleanse(p,n);}
bool randomBytes(uint8_t* out,size_t n){return RAND_bytes(out,n)==1;}
bool available(uint64_t& space){space=1024ULL<<20;return true;}
#endif
void put(uint8_t* p, uint64_t v, unsigned bytes) {
    for(unsigned i=bytes;i>0;--i){p[i-1]=uint8_t(v);v>>=8;}
}
uint64_t number(const uint8_t* p,unsigned n){
    uint64_t v=0;
    for(unsigned i=0;i<n;++i)v=(v<<8)|p[i];
    return v;
}

struct Direction {
    std::array<uint8_t,32> key{};
    uint64_t seq=0;
    ~Direction(){erase(key.data(),key.size());}
    bool derive(const Key& secret,const uint8_t* salt,const char* label) {
        const auto info=reinterpret_cast<const uint8_t*>(label);
#ifdef __3DS__
        return mbedtls_hkdf(mbedtls_md_info_from_type(MBEDTLS_MD_SHA256),salt,40,
            secret.data(),secret.size(),info,std::strlen(label),key.data(),key.size())==0;
#else
        EVP_PKEY_CTX* c=EVP_PKEY_CTX_new_id(EVP_PKEY_HKDF,nullptr);
        size_t n=key.size();
        bool ok=c && EVP_PKEY_derive_init(c)>0 && EVP_PKEY_CTX_set_hkdf_md(c,EVP_sha256())>0 &&
            EVP_PKEY_CTX_set1_hkdf_salt(c,salt,40)>0 &&
            EVP_PKEY_CTX_set1_hkdf_key(c,secret.data(),secret.size())>0 &&
            EVP_PKEY_CTX_add1_hkdf_info(c,info,std::strlen(label))>0 &&
            EVP_PKEY_derive(c,key.data(),&n)>0 && n==key.size();
        EVP_PKEY_CTX_free(c);
        return ok;
#endif
    }
    bool crypt(bool sending,uint8_t* frame,size_t size){
        if(seq==UINT64_MAX)return false;
        uint8_t nonce[12]={};
        put(nonce+4,seq++,8);
        uint8_t* data=frame+4;
        uint8_t* tag=data+size;
#ifdef __3DS__
        mbedtls_chachapoly_context ctx;
        mbedtls_chachapoly_init(&ctx);
        bool ok=mbedtls_chachapoly_setkey(&ctx,key.data())==0 &&
            (sending ? mbedtls_chachapoly_encrypt_and_tag(&ctx,size,nonce,frame,4,data,data,tag)
                     : mbedtls_chachapoly_auth_decrypt(&ctx,size,nonce,frame,4,tag,data,data))==0;
        mbedtls_chachapoly_free(&ctx);
#else
        EVP_CIPHER_CTX* ctx=EVP_CIPHER_CTX_new();
        int n=0;
        bool ok=ctx && EVP_CipherInit_ex(ctx,EVP_chacha20_poly1305(),nullptr,key.data(),nonce,sending)==1 &&
            (sending||EVP_CIPHER_CTX_ctrl(ctx,EVP_CTRL_AEAD_SET_TAG,16,tag)==1) &&
            EVP_CipherUpdate(ctx,nullptr,&n,frame,4)==1 && EVP_CipherUpdate(ctx,data,&n,data,size)==1 &&
            EVP_CipherFinal_ex(ctx,data+n,&n)==1 &&
            (!sending||EVP_CIPHER_CTX_ctrl(ctx,EVP_CTRL_AEAD_GET_TAG,16,tag)==1);
        EVP_CIPHER_CTX_free(ctx);
#endif
        return ok;
    }
};

bool safePath(View rel) {
    if(rel.size()>490)return false;
    if(rel.empty())return true;
    unsigned depth=0;
    for(;;){
        auto slash=rel.find('/');
        auto leaf=rel.substr(0,slash);
        if(leaf.empty() || leaf.size()>250 || leaf=="." || leaf==".." ||
           leaf.back()=='.' || leaf.back()==' ' || ++depth>18)return false;
        for(unsigned char c:leaf)
            if(c<32 || c==127 || View(":\\*?\"<>|").find(c)!=View::npos)return false;
        if(slash==View::npos)return true;
        rel.remove_prefix(slash+1);
    }
}
std::string lower(View value){
    std::string out(value);
    for(char& c:out) if(c>='A'&&c<='Z')c+='a'-'A';
    return out;
}
View bare(View path) {
    if(path.ends_with(part))path.remove_suffix(part.size());
    else if(path.ends_with(backup))path.remove_suffix(backup.size());
    return path;
}
bool gameRoot(View path,bool directory) {
    if(path.empty())return directory;
    auto first=path.find('/');
    if(!directory && first==View::npos)return true;
    const auto name=lower(path.substr(0,first));
    return name=="roms"||name=="rom"||name=="games"||name=="nds"||name=="saves";
}
bool player(View path,View& rest){
    if(!path.starts_with("_aura/p/"))return false;
    path.remove_prefix(8);
    auto id=path.substr(0,path.find('/'));
    if(id.empty()||id.size()>8||id.find_first_not_of("0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz")!=View::npos)return false;
    rest=path.size()>id.size()?path.substr(id.size()+1):View{};
    return true;
}
// Do not treat a portrait as a generic picture path. Only an exact canonical
// UID plus the fixed profile filename (and one transaction suffix) qualifies.
View portraitOwner(View path) {
    path=bare(path);
    if(path.size()!=8+8+13 || !path.starts_with("_aura/p/") ||
       !path.ends_with("/portrait.bin"))return {};
    auto id=path.substr(8,8);
    return id.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789")==View::npos ? id : View{};
}
bool validPortraitFile(const std::string& path,View id){
    // Lens publishes the manifest before its optional portraits. Consult disk
    // because the renderer intentionally keeps its previous snapshot until close.
    const std::string manifest=root+"_aura/profiles/profiles.json";
    struct stat st{};
    if(stat(manifest.c_str(),&st) || !S_ISREG(st.st_mode) || st.st_size<=0 || st.st_size>65536)return false;
    FILE* f=std::fopen(manifest.c_str(),"rb");
    if(!f)return false;
    std::string json(size_t(st.st_size),'\0');
    bool ok=std::fread(json.data(),1,json.size(),f)==json.size() &&
        std::fgetc(f)==EOF && !std::ferror(f);
    aura::ProfilesManifest profiles;
    if(std::fclose(f) || !ok || !aura::ParseProfilesManifestJson(json,profiles))return false;
    aura::Portrait decoded;
    for(const auto& profile:profiles.profiles)
        if(profile.uid8==id)
            return aura::LoadPortrait(path.c_str(),profile.uid8.c_str(),profile.avatarId,decoded);
    return false;
}
bool allow(View path,bool dir,bool write) {
    if(!safePath(path))return false;
    if(!dir && !portraitOwner(path).empty())return true;
    if(!write && AllowBackupLink(path,dir))return true;
    path=bare(path);
    if(AllowHomebrewLink(path,dir,write))return true;
    if(!write && (dir ? (path=="luma/payloads"||path=="_nds") :
        (path=="luma/config.ini"||path=="_nds/nds-bootstrap.ini")))return true;
    View rest;
    if(dir)return !write && (gameRoot(path,true)||path=="_aura"||path=="_aura/profiles"||
        path=="_aura/profiles/.quarantine"||path=="_aura/saves"||path=="_aura/p"||
        (player(path,rest)&&(rest.empty()||rest=="nds")));
    if(path=="_aura/profiles/profiles.json")return true;
    if(!write && (path=="_aura/profiles/active_save_owner.json"||
        path=="_aura/playtime.json"||path=="_aura/playtime.txt"))return true;
    if(player(path,rest)){
        if(rest=="profile.json")return true;
        if(!write&&(rest=="playtime.json"||rest=="playtime.txt"))return true;
        if(!rest.starts_with("nds/")||rest.substr(4).find('/')!=View::npos)return false;
    }else if(!gameRoot(path,false))return false;
    auto name=lower(path);
    return name.ends_with(".sav") || name.ends_with(".sav.meta") || name.ends_with(".sav.sha256");
}
bool regular(const std::string& path){
    struct stat s{};
    return stat(path.c_str(),&s)==0 && S_ISREG(s.st_mode);
}
bool absent(const std::string& path){
    struct stat s{};
#ifdef __3DS__
    return stat(path.c_str(),&s)!=0 && errno==ENOENT;
#else
    return lstat(path.c_str(),&s)!=0 && errno==ENOENT;
#endif
}
// This slot belongs exclusively to signed updates. A damaged inbox must
// not block retries, but a pending verified package or recovery backup
// must survive, even when Lens sends a different filename or payload.
bool damagedAirUpdate(const std::string& path){
    if(path!=root+"_aura/update/air.aup"||!absent(path+".bak"))return false;
    struct stat st{};
#ifdef __3DS__
    if(stat(path.c_str(),&st)!=0||!S_ISREG(st.st_mode))return false;
#else
    if(lstat(path.c_str(),&st)!=0||!S_ISREG(st.st_mode))return false;
#endif
    update::Package queued;
    return !update::inspect(path.c_str(),queued)||!update::verifyPayload(queued);
}
bool makeDirs(const std::string& rel){
    for(auto at=rel.find('/');at!=std::string::npos;at=rel.find('/',at+1)){
        auto dir=root+rel.substr(0,at);
        if(mkdir(dir.c_str(),0755)!=0){
            if(errno!=EEXIST)return false;
            struct stat st{};
#ifdef __3DS__
            if(stat(dir.c_str(),&st) || !S_ISDIR(st.st_mode))return false;
#else
            if(lstat(dir.c_str(),&st) || !S_ISDIR(st.st_mode))return false;
#endif
        }
    }
    return true;
}

// Transfer destinations are derived locally. Do not expose a general file write
// operation or let an asset name change the meaning of its parent directory.
bool transferName(PushKind kind,View raw,uint64_t size,std::string& name){
    if (!size || size > kPushMaxPayloadBytes || !SanitizePushFilename(raw,name) ||
        name.front()==' ' || name.find(" .")!=std::string::npos) return false;
    switch(kind){
        case PushKind::AuraUpdate: return name=="Aura.aup" && size>=1024 && size<=update::limit;
        case PushKind::Cia: return size>=0x20 && EndsWithAsciiInsensitive(name,".cia");
        case PushKind::NdsRom: return size>=512 && size<=(512ULL<<20) && EndsWithAsciiInsensitive(name,".nds");
        case PushKind::ThemeJson: return size<=(1ULL<<20) && EndsWithAsciiInsensitive(name,".json");
        case PushKind::CoverBmp: return size<=(8ULL<<20) && EndsWithAsciiInsensitive(name,".bmp");
        case PushKind::EffectJson: return size<=(32ULL<<10);
        case PushKind::EffectSprite: return size<=(64ULL<<10);
        default: return false;
    }
}

// Independently enforce the same game header and title-class checks as Lens.
bool validGameHeader(PushKind kind,const uint8_t* h,uint64_t size){
    auto word=[h](size_t i)->uint64_t{
        return h[i] | uint32_t(h[i+1])<<8 | uint32_t(h[i+2])<<16 | uint32_t(h[i+3])<<24;
    };
    if(kind==PushKind::Cia)
        return size>=32 && word(0)==0x2020 && !h[4] && !h[5] && word(8) && word(12)
            && word(24) && !word(28);
    if(kind!=PushKind::NdsRom)return true;
    if(size<512 || (h[18]!=0&&h[18]!=2&&h[18]!=3) ||
       aura::NdsBannerCrc16(h,0x15e)!=(h[0x15e]|h[0x15f]<<8))return false;
    for(size_t p:{0x20,0x30})
        if(word(p)<512 || !word(p+12) || word(p)+word(p+12)>size)return false;
    return true;
}

struct PendingPart {
    std::string path;
    FILE* file=nullptr;
    bool owned=false;
    bool openNew(){
        int f=open(path.c_str(),O_WRONLY|O_CREAT|O_EXCL,0600);
        if(f<0)return false;
        owned=true;
        file=fdopen(f,"wb");
        if(!file)close(f);
        return file!=nullptr;
    }
    bool syncClose(){
        bool ok=aura_fs_sync_file(file);
        if(std::fclose(file)!=0)ok=false;
        file=nullptr;
        return ok;
    }
    ~PendingPart(){
        if(file)std::fclose(file);
        if(owned)std::remove(path.c_str());
    }
};

struct Session {
    int fd;
    std::atomic<bool>& stop;
    uint64_t deadline;
    uint8_t model;
    AirInbox& inbox;
    Direction sendKey,receiveKey;
    std::array<uint8_t,chunk+20> frame{};
    std::string rollback;
    Session(int socket,std::atomic<bool>& stopping,uint64_t until,uint8_t hw,AirInbox& ui)
        :fd(socket),stop(stopping),deadline(until),model(hw),inbox(ui){}
    ~Session(){
        // Disconnect between the two rename operations must not strand the
        // live file under its temporary backup name.
        if(!rollback.empty()&&absent(rollback))
            std::rename((rollback+std::string(backup)).c_str(),rollback.c_str());
        erase(frame.data(),frame.size());
    }
    bool io(bool sending,uint8_t* data,size_t n) {
        auto stalled=clockMs()+30000;
        while(n && !stop.load() && clockMs()<deadline && clockMs()<stalled){
            auto count=sending?send(fd,data,n,0):recv(fd,data,n,0);
            if(count>0){n-=size_t(count);data+=count;stalled=clockMs()+30000;}
            else if(count<0&&(errno==EAGAIN||errno==EWOULDBLOCK||errno==EINTR))pauseIO();
            else return false;
        }
        return !n;
    }
    bool transmit(const void* ptr,size_t n) {
        if(!n||n>chunk)return false;
        put(frame.data(),n,4);
        if(ptr!=frame.data()+4)std::memcpy(frame.data()+4,ptr,n);
        return sendKey.crypt(true,frame.data(),n)&&io(true,frame.data(),n+20);
    }
    bool status(uint8_t value=0){return transmit(&value,1);}
    bool value(uint64_t v){
        uint8_t bytes[9]={};put(bytes+1,v,8);
        return transmit(bytes,sizeof(bytes));
    }
    size_t read(){
        auto* p=frame.data();
        if(!io(false,p,4))return 0;
        size_t n=number(p,4);
        if(!n||n>chunk||!io(false,p+4,n+16)||!receiveKey.crypt(false,p,n))return 0;
        return n;
    }
    bool list(const std::string& path){
        if(!allow(path,true,false))return status(1);
        DIR* d=opendir((root+path).c_str());
        if(!d)return errno==ENOENT?value(0):status(1);
        Bytes out;
        bool ok=true;
        for(;;){
            if(stop.load()||clockMs()>=deadline){ok=false;break;}
            errno=0;
            auto* e=readdir(d);
            if(!e){ok=errno==0;break;}
            std::string name(e->d_name);
            if(name=="."||name=="..")continue;
            std::string child=path.empty()?name:path+"/"+name;
            bool archived=path.starts_with("3ds/Checkpoint/") || path.starts_with("_aura/saves/") ||
                (path.starts_with("_aura/p/") && path.find("/3ds")!=std::string::npos);
            if(!safePath(child)){
                if(archived){ok=false;break;}
                continue;
            }
            if(path.empty() && !gameRoot(child,true) && child!="_aura" && child!="Nintendo 3DS" && lower(name)!="boot.firm" && lower(name)!="boot.3dsx" && lower(name)!="_nds" && lower(name)!="3ds" && !lower(name).ends_with(".dsv") &&
               !lower(name).ends_with(".nds") && lower(name).find(".sav")==std::string::npos)continue;
            struct stat st{};
            if(stat((root+child).c_str(),&st)!=0){ok=false;break;}
            const bool isDirectory=S_ISDIR(st.st_mode);
            if((archived || path.starts_with("Nintendo 3DS")) && !AllowBackupLink(child,isDirectory)
                && !(path.ends_with("/content") && !isDirectory && lower(name).ends_with(".app")))continue;
            auto i=out.size();
            if(i+11+name.size()>524288){ok=false;break;}
            out.resize(i+11+name.size());
            out[i]=S_ISDIR(st.st_mode)?1:0;
            put(&out[i+1],uint64_t(st.st_size),8);put(&out[i+9],name.size(),2);
            std::memcpy(&out[i+11],name.data(),name.size());
        }
        closedir(d);
        if(!ok)return status(1);
        if(!value(out.size()))return false;
        for(size_t i=0;i<out.size();i+=chunk)
            if(!transmit(out.data()+i,std::min<size_t>(chunk,out.size()-i)))return false;
        return true;
    }
    bool download(const std::string& path,bool header){
        if(header?(!gameRoot(path,false)||!lower(path).ends_with(".nds")):!allow(path,false,false))return status(1);
        const auto full=root+path;
        struct stat st{};
        if(stat(full.c_str(),&st)!=0||!S_ISREG(st.st_mode))return status(1);
        uint64_t left=header?352:uint64_t(st.st_size);
        if(left>maxFile||left>uint64_t(st.st_size) ||
            (!portraitOwner(path).empty() && left>aura::kPortraitBytes))return status(1);
        FILE* f=std::fopen(full.c_str(),"rb");
        if(!f)return status(1);
        bool ok=value(left);
        while(ok&&left){
            size_t n=std::min<uint64_t>(left,chunk);
            ok=std::fread(frame.data()+4,1,n,f)==n&&transmit(frame.data()+4,n);
            left-=n;
        }
        std::fclose(f);
        return ok;
    }
    bool stage(const std::string& path,uint64_t n) {
        if(!n||n>maxFile||!path.ends_with(part)||!allow(path,false,true))return status(1);
        const View owner=portraitOwner(path);
        if(!owner.empty() && n!=aura::kPortraitBytes)return status(1);
        uint64_t space=0;
        if(!available(space)||space<n+(128ULL<<20))return status(2);
        if(!makeDirs(path))return status(1);
        auto full=root+path;
        int file=open(full.c_str(),O_WRONLY|O_CREAT|O_EXCL,0600);
        if(file<0)return status(1);
        FILE* f=fdopen(file,"wb");
        if(!f){close(file);std::remove(full.c_str());return status(1);}
        bool ok=status();
        while(ok&&n){
            size_t count=read();
            ok=count&&count<=n&&std::fwrite(frame.data()+4,1,count,f)==count;
            if(ok)n-=count;
        }
        if(ok)ok=aura_fs_sync_file(f);
        if(std::fclose(f)!=0)ok=false;
        if(!ok){std::remove(full.c_str());return false;}
        if(!owner.empty()&&!validPortraitFile(full,owner)){
            std::remove(full.c_str());
            return status(1);
        }
        return status();
    }
    bool move(const std::string& path,const std::string& to){
        if(!allow(path,false,true)||!allow(to,false,true)||bare(path)!=bare(to))return status(1);
        bool stash=path==bare(path)&&to.ends_with(backup);
        bool promote=path.ends_with(part)&&to==bare(to);
        bool restore=path.ends_with(backup)&&to==bare(to);
        if(!(stash||promote||restore)||(!rollback.empty()&&rollback!=root+to))return status(1);
        const std::string src=root+path,dest=root+to;
        const View owner=portraitOwner(to);
        if(promote&&!owner.empty()&&!validPortraitFile(src,owner))return status(1);
        if(!regular(src)||!absent(dest)||std::rename(src.c_str(),dest.c_str())!=0)return status(1);
        if(stash)rollback=src;
        else rollback.clear();
        return status();
    }
    bool approve(const PendingIncomingPush& request,bool& eraseCia){
        const auto limit=std::min(deadline,clockMs()+60000);
        {
            std::lock_guard<AirInbox> guard(inbox);
            ++inbox.ticket;
            inbox.pending=request;
            inbox.answer=0;
        }
#ifdef AURA_SECURE_HOST
        inbox.Decide(inbox.ticket,!regular(root+".decline"),false);
#endif
        for(;;){
            {
                std::lock_guard<AirInbox> guard(inbox);
                const bool expired=stop.load()||clockMs()>=limit;
                if(expired||inbox.answer){
                    const bool allow=!expired&&inbox.answer==1;
                    eraseCia=inbox.eraseCia;
                    inbox.pending.reset();
                    inbox.message=allow?"Receiving "+request.filename:"Transfer declined";
                    return allow;
                }
            }
            pauseIO();
        }
    }
    bool receiveFile(View body){
        if(body.size()<=41 || body.size()>41+128 || !rollback.empty())return status(1);
        const auto* b=reinterpret_cast<const uint8_t*>(body.data());
        PendingIncomingPush request;
        request.kind=static_cast<PushKind>(b[0]);
        request.payloadSize=number(b+1,8);
        std::memcpy(request.expectedSha256.data(),b+9,32);
        const auto kind=request.kind;
        const auto size=request.payloadSize;
        if(!transferName(kind,body.substr(41),size,request.filename))return status(1);
        if(kind==PushKind::Cia && inbox.installers.size()>=64)return status(6);
        const bool effect=kind==PushKind::EffectJson||kind==PushKind::EffectSprite;
        const std::string effects=root+"_aura/effects";
        std::string leaf;
        auto dest=ResolvePushDestination(kind,request.filename);
        if(!dest.starts_with("sdmc:/")||!safePath(View(dest).substr(6)))return status(1);
        request.destPath=root+dest.substr(6);
        bool repairUpdate=false;
        if(effect){
            if(!ParseEffectWireFilename(kind,request.filename,request.effectId,leaf))return status(1);
            const auto live=effects+"/"+request.effectId;
            if(!absent(live)||!absent(live+".bak"))return status(3);
            if(!inbox.fxId.empty()&&inbox.fxId!=request.effectId)return status(6);
            if(kind==PushKind::EffectSprite&&inbox.sprites.size()>=32)return status(6);
            if(!inbox.fxDir.empty()&&!absent(inbox.fxDir+"/"+leaf))return status(3);
        }else if(!absent(request.destPath)){
            repairUpdate=kind==PushKind::AuraUpdate&&damagedAirUpdate(request.destPath);
            if(!repairUpdate)return status(3);
        }
        if(!effect&&kind!=PushKind::AuraUpdate&&!absent(request.destPath+std::string(part)))return status(3);
        uint64_t space=0;
        if(!available(space)||space<size+(16ULL<<20))return status(2);
        bool eraseCia=false;
        if(!approve(request,eraseCia))return status(4);
        // Only this approved file can outlive the pairing window. Never admit a
        // new operation after the original deadline, even on this connection.
        struct Guard {
            AirInbox& inbox;
            uint64_t& until;
            uint64_t saved;
            Guard(AirInbox& ui,uint64_t& end):inbox(ui),until(end),saved(end){
                inbox.inFlight.store(true);
                until=clockMs()+6ULL*60*60*1000;
            }
            ~Guard(){until=saved;inbox.inFlight.store(false);}
        } guard(inbox,deadline);
        auto fail=[this](uint8_t code){
            inbox.Notify("Transfer failed. Check Aura Lens.");
            return status(code);
        };
        if(!available(space)||space<size+(16ULL<<20))return fail(2);
        if(effect){
            if(inbox.fxDir.empty()){
                uint8_t id[8]{};
                if(!randomBytes(id,sizeof(id)))return fail(5);
                auto dir="_aura/effects/.staging/air-"+std::to_string(number(id,8));
                if(!makeDirs(dir)||mkdir((root+dir).c_str(),0755)!=0)return fail(5);
                inbox.fxDir=root+dir;
                inbox.fxId=request.effectId;
            }
            request.destPath=inbox.fxDir+"/"+leaf;
        }
        const auto& full=request.destPath;
        if(!makeDirs(full.substr(root.size())))return fail(5);
        PendingPart temp{full+std::string(part)};
        if(kind==PushKind::AuraUpdate&&!absent(temp.path)){
            // A power loss can strand a .lens-part file. Never delete or
            // truncate it while receiving a retry.
            uint8_t id[8]{};
            if(!randomBytes(id,sizeof(id)))return fail(5);
            temp.path+="-"+std::to_string(number(id,8));
        }
        if((!repairUpdate&&!absent(full))||!absent(temp.path))return fail(3);
        if(!temp.openNew())return fail(5);
        if(!status())return false;
        uint64_t received=0;
        auto next=clockMs()+500;
        while(received<size){
            const auto n=read();
            if(!n||n>size-received||std::fwrite(frame.data()+4,1,n,temp.file)!=n){
                inbox.Notify("Transfer interrupted. File discarded.");
                return false;
            }
            received+=n;
            if(clockMs()>=next){
                inbox.Notify("Receiving "+std::to_string(received*100/size)+"%  "+request.filename);
                next=clockMs()+500;
            }
        }
        if(!temp.syncClose())return fail(5);
        inbox.Notify("Checking "+request.filename);
        // Verify bytes read back from storage, not merely the incoming stream.
        std::unique_ptr<FILE,decltype(&std::fclose)> verify(std::fopen(temp.path.c_str(),"rb"),&std::fclose);
        if(!verify)return fail(5);
        Sha256 hash, payload;
        auto heartbeat=clockMs()+3000;
        for(uint64_t left=size;left;){
            auto n=static_cast<size_t>(std::min<uint64_t>(left,chunk));
            if(stop.load()||clockMs()>=deadline||std::fread(frame.data()+4,1,n,verify.get())!=n)return fail(5);
            if(left==size&&!validGameHeader(kind,frame.data()+4,size))return fail(5);
            hash.Update(frame.data()+4,n);
            if(kind==PushKind::AuraUpdate){
                // First record always contains the complete 512-byte envelope.
                const size_t skip=left==size ? 512 : 0;
                if(n<skip)return fail(5);
                payload.Update(frame.data()+4+skip,n-skip);
            }
            left-=n;
            if(clockMs()>=heartbeat){
                if(!status(7))return false;
                inbox.Notify("Checking "+std::to_string((size-left)*100/size)+"%  "+request.filename);
                heartbeat=clockMs()+3000;
            }
        }
        if(std::fgetc(verify.get())!=EOF||std::ferror(verify.get()))return fail(5);
        if(std::fclose(verify.release())!=0)return fail(5);
        const auto digest=hash.Final();
        if(digest!=request.expectedSha256)return fail(5);
        std::string error;
        CiaMetadata metadata{};
        if(kind==PushKind::Cia&&(!InspectCiaFileMetadata(temp.path,metadata,error) ||
            (metadata.titleId>>32)!=0x00040000 || !uint32_t(metadata.titleId)))return fail(5);
        if(kind==PushKind::AuraUpdate){
            update::Package p;
            if(!update::inspect(temp.path.c_str(),p)||Sha256ToHex(payload.Final())!=p.digest)return fail(5);
#ifdef __3DS__
            uint16_t current=0;
            if(!update::runningNative()||!update::installed(current)||current>=p.build)return fail(8);
#endif
        }
        if(repairUpdate&&!damagedAirUpdate(full))return fail(3);
        if(stop.load()||(!repairUpdate&&!absent(full))||!SafeCommitPartFile(temp.path,full,error,repairUpdate))return fail(5);
        temp.owned=false;
        if(kind==PushKind::EffectSprite){
            inbox.sprites.push_back({leaf,Sha256ToHex(digest)});
        }else if(kind==PushKind::EffectJson){
            const auto live=effects+"/"+request.effectId;
            if(!absent(live)||!absent(live+".bak")||
                !CommitStagedEffectBundleGen(effects,request.effectId,inbox.fxDir,inbox.sprites,error)){
                inbox.ClearStaging();
                return fail(5);
            }
            inbox.fxDir.clear();
            inbox.ClearStaging();
            inbox.reloadEffects=true;
        }else if(kind==PushKind::Cia){
            inbox.installers.push_back({{kind,request.filename,full,metadata.titleId,size,Sha256ToHex(digest)},eraseCia});
        }else inbox.reloadLibrary=true;
        if(kind==PushKind::AuraUpdate)inbox.updateReady=true;
        inbox.Notify(kind==PushKind::AuraUpdate?"Close Air Sync to review Aura.":kind==PushKind::Cia?"CIA saved. Close to review installs.":"Verified "+request.filename);
        uint8_t receipt[33]={};
        std::memcpy(receipt+1,digest.data(),digest.size());
        // Preserve the last verified delivery before the acknowledgment can be lost.
        // Never log a filename, user identity or key. Failure here cannot uncommit a copy.
        if(kind==PushKind::Cia || kind==PushKind::NdsRom || kind==PushKind::AuraUpdate) {
            const std::string rel="_aura/update/last-push.bin";
            receipt[0]=static_cast<uint8_t>(kind);
            if(makeDirs(rel)) aura_atomic_write_bytes((root+rel).c_str(),receipt,sizeof(receipt));
            receipt[0]=0;
        }
        return transmit(receipt,sizeof(receipt));
    }
    bool process(){
        auto n=read();
        if(!n||n>1050)return false;
        uint8_t op=frame[4];
        View body(reinterpret_cast<const char*>(frame.data()+5),n-1);
        if(op==10)return receiveFile(body);
        if(op==11 && body.empty()){
#ifdef __3DS__
            uint16_t build=0;
            return value(update::runningNative() && update::installed(build) ? build : 0);
#else
            return value(2);
#endif
        }
        if(op==12 && body.empty()){
            // Fixed file names and lengths. No path or read range supplied by the peer.
            uint8_t reply[1+33+80]={};
            auto readReceipt=[&](const char* rel,size_t count,uint8_t* out,bool exact) {
                const auto path=root+rel;
                if(!regular(path))return;
                FILE* f=std::fopen(path.c_str(),"rb");
                if(!f)return;
                const auto n=std::fread(out,1,count,f);
                const bool valid=(!exact || n==count) && std::fgetc(f)==EOF && !std::ferror(f);
                if(std::fclose(f)!=0 || !valid) std::memset(out,0,count);
            };
            readReceipt("_aura/update/last-push.bin",33,reply+1,true);
            readReceipt("_aura/update/last-install.txt",80,reply+34,false);
            return transmit(reply,sizeof(reply));
        }
        auto split=body.find('\0');
        const std::string path(body.substr(0,split));
        View extra=split==View::npos?View{}:body.substr(split+1);
        if(!safePath(path) || ((op==4||op==5)!=(split!=View::npos)))return status(1);
        switch(op){
            case 1:return list(path);
            case 2:return download(path,false);
            case 3:return download(path,true);
            case 4:return extra.size()==8?stage(path,number(reinterpret_cast<const uint8_t*>(extra.data()),8)):status(1);
            case 5:return move(path,std::string(extra));
            case 6:{
                if(!(path.ends_with(backup)||path.ends_with(part))||!allow(path,false,true))return status(1);
                // Only a stale checksum may be retired without a live replacement.
                if(path.ends_with(backup)&&!bare(path).ends_with(".sav.sha256")&&!regular(root+std::string(bare(path))))return status(1);
                const auto full=root+path;
                if(!regular(full)||std::remove(full.c_str())!=0)return status(1);
                // Discarding an unrelated checksum must not cancel recovery
                // of a live save if Lens disconnects before promotion.
                if(path.ends_with(backup)&&rollback==root+std::string(bare(path)))rollback.clear();
                return status();
            }
            case 7:{uint64_t space=0;return available(space)?value(space):status(1);}
            case 8:{
                View test=path;
                if(test.ends_with(".bak"))test.remove_suffix(4);
                else if(test.ends_with(".part"))test.remove_suffix(5);
                // Lens also checks local recovery markers before replacing a
                // portrait. These two bare suffixes are existence-only probes.
                if(test!=path && !portraitOwner(test).empty() && !test.ends_with("/portrait.bin"))return status(1);
                if(path!="luma/config.bin"&&!allow(test,false,false)&&!allow(test,true,false))return status(1);
                struct stat st{};
                int r=stat((root+path).c_str(),&st);
                if(r!=0&&errno!=ENOENT)return status(1);
                uint8_t reply[2]={0,uint8_t(r==0)};
                return transmit(reply,sizeof(reply));
            }
            case 9:{uint8_t reply[2]={0,model};return transmit(reply,sizeof(reply));}
            default:return false;
        }
    }
    void run(const Key& secret){
        int flags=fcntl(fd,F_GETFL,0);
        if(flags<0||fcntl(fd,F_SETFL,flags|O_NONBLOCK)<0)return;
        auto until=deadline;
        deadline=std::min(deadline,clockMs()+3000);
        uint8_t salt[40]{};
        if(!io(false,salt,20)||std::memcmp(salt,magic,4)!=0)return;
        std::memcpy(salt+20,magic,4);
        if(!randomBytes(salt+24,16)||!io(true,salt+20,20))return;
        if(!receiveKey.derive(secret,salt,"ASL1 client")||!sendKey.derive(secret,salt,"ASL1 console"))return;
        if(read()!=1||frame[4]!=0)return;
        uint8_t ok[5]={0,'A','S','L','1'};
        if(!transmit(ok,sizeof(ok)))return;
        deadline=until;
        while(!stop.load()&&clockMs()<deadline&&process()){}
    }
};
}
void AirInbox::ClearStaging(){
    if(!fxDir.empty()){
        for(const auto& item:sprites)std::remove((fxDir+"/"+item.filename).c_str());
        std::remove((fxDir+"/effect.json").c_str());
        rmdir(fxDir.c_str());
    }
    sprites.clear();fxDir.clear();fxId.clear();
}
#ifdef __3DS__
void SecureAir::Run(void* instance){
    auto* self=static_cast<SecureAir*>(instance);
    while(!self->stop.load()&&clockMs()<self->deadline){
        int fd=accept(self->listener,nullptr,nullptr);
        if(fd<0){
            if(errno!=EAGAIN&&errno!=EWOULDBLOCK&&errno!=EINTR)break;
            svcSleepThread(25000000);
            continue;
        }
        Session(fd,self->stop,self->deadline,self->model,self->inbox).run(self->key);
        close(fd);
    }
    self->stop.store(true);
}
bool SecureAir::Start(bool isNew,std::string& ip,std::string& shown){
    Stop();
    auto host=gethostid();
    in_addr addr{};addr.s_addr=uint32_t(host);
    char str[32]{};
    if(!addr.s_addr||!inet_ntop(AF_INET,&addr,str,sizeof(str))||!randomBytes(key.data(),key.size()))return false;
    listener=socket(AF_INET,SOCK_STREAM,IPPROTO_IP);
    if(listener<0){Stop();return false;}
    int yes=1;
    setsockopt(listener,SOL_SOCKET,SO_REUSEADDR,&yes,sizeof(yes));
    sockaddr_in local{};local.sin_family=AF_INET;local.sin_port=htons(5002);local.sin_addr.s_addr=INADDR_ANY;
    int flags=fcntl(listener,F_GETFL,0);
    if(flags<0||fcntl(listener,F_SETFL,flags|O_NONBLOCK)<0||
       bind(listener,reinterpret_cast<sockaddr*>(&local),sizeof(local))!=0||listen(listener,1)!=0){
        Stop();return false;
    }
    inbox.message.clear();
    deadline=clockMs()+15*60*1000;
    stop.store(false);
    model=isNew?2:1;
    thread=threadCreate(&SecureAir::Run,this,96*1024,0x30,-2,false);
    if(!thread){Stop();return false;}
    ip=str;shown=PairingText(key);
    return true;
}
void SecureAir::Stop(){
    stop.store(true);
    if(thread){threadJoin(thread,U64_MAX);threadFree(thread);thread=nullptr;}
    if(listener>=0){close(listener);listener=-1;}
    erase(key.data(),key.size());
    inbox.ClearStaging();
}
#endif
}
