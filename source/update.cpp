#include "aura3ds/update.hpp"
#include "aura3ds/push_protocol.hpp"
#include "aura/aura_atomic_fs.h"
#include "devkey.hpp"
#include <memory>
#include <sys/stat.h>
#ifdef __3DS__
#include <3ds.h>
#include <mbedtls/pk.h>
#else
#include <openssl/pem.h>
#endif

namespace aura3ds::update {
namespace {
using File = std::unique_ptr<FILE, decltype(&std::fclose)>;
bool authentic(const uint8_t* h) {
#ifdef __3DS__
    mbedtls_pk_context pk;
    mbedtls_pk_init(&pk);
    auto hash = Sha256Compute(h,256);
    bool ok = !mbedtls_pk_parse_public_key(&pk, reinterpret_cast<const uint8_t*>(devKey), sizeof(devKey)) &&
        !mbedtls_pk_verify(&pk, MBEDTLS_MD_SHA256, hash.data(), hash.size(), h+256, 256);
    mbedtls_pk_free(&pk);
    return ok;
#else
    BIO* b = BIO_new_mem_buf(devKey,-1);
    auto* key = b ? PEM_read_bio_PUBKEY(b,nullptr,nullptr,nullptr) : nullptr;
    BIO_free(b);
    auto* ctx = EVP_MD_CTX_new();
    bool ok = key && ctx && EVP_DigestVerifyInit(ctx,nullptr,EVP_sha256(),nullptr,key)==1 &&
        EVP_DigestVerify(ctx,h+256,256,h,256)==1;
    EVP_MD_CTX_free(ctx);
    EVP_PKEY_free(key);
    return ok;
#endif
}
bool field(const uint8_t* raw, size_t length, std::string& value) {
    value.clear();
    for (size_t i=0;i<length;i++) {
        if (!raw[i]) {
            for (size_t j=i+1;j<length;j++) if (raw[j]) return false;
            return !value.empty();
        }
        if (raw[i]<32 || raw[i]>126) return false;
        value += static_cast<char>(raw[i]);
    }
    return false;
}
}
bool inspect(const char* path, Package& out) {
    uint8_t h[512];
    File f(std::fopen(path,"rb"),std::fclose);
    if (!f || fread(h,1,sizeof(h),f.get())!=sizeof(h) ||
        memcmp(h,"AURADEV1",8) || !authentic(h)) return false;
    for (size_t i=246;i<256;i++) if (h[i]) return false;
    Package p;
    uint64_t id;
    memcpy(&id,h+8,8);
    memcpy(&p.build,h+16,2);
    memcpy(&p.size,h+18,4);
    if (id!=title || !p.build || p.size<512 || p.size>limit-512 ||
        fseek(f.get(),0,SEEK_END) || ftell(f.get())!=static_cast<long>(p.size+512) ||
        !field(h+54,32,p.version) || !field(h+86,160,p.notes)) return false;
    std::array<uint8_t,32> digest{};
    memcpy(digest.data(),h+22,32);
    p.digest=Sha256ToHex(digest);
    p.path=path;
    out=p;
    return true;
}
bool newest(uint16_t current, Package& out, bool& invalid) {
    out={};
    invalid=false;
    for (const char* path:sources) {
        struct stat st{};
        if (stat(path,&st)) { if (errno!=ENOENT) invalid=true; continue; }
        Package p;
        if (!inspect(path,p)) { invalid=true; continue; }
        if (p.build<=current || p.build<=out.build) continue;
        // A signed header alone does not ensure the copy completed intact.
        // Fall back to the next inbox instead of repeatedly offering bad data.
        if (!verifyPayload(p)) { invalid=true; continue; }
        out=p;
    }
    return out.build!=0;
}
static bool streamPayload(const Package& p,FILE* dest) {
    File src(std::fopen(p.path.c_str(),"rb"),std::fclose);
    if (!src || fseek(src.get(),512,SEEK_SET)) return false;
    Sha256 hash;
    uint8_t buf[8192];
    for (size_t left=p.size;left;) {
        const auto n=std::min(left,sizeof(buf));
        if (fread(buf,1,n,src.get())!=n || (dest && fwrite(buf,1,n,dest)!=n)) return false;
        hash.Update(buf,n);
        left-=n;
    }
    return fgetc(src.get())==EOF && !ferror(src.get()) && Sha256ToHex(hash.Final())==p.digest;
}
bool verifyPayload(const Package& p) {
    return streamPayload(p,nullptr);
}
bool extract(const Package& p,const char* output) {
    const std::string part=std::string(output)+".part";
    File dest(std::fopen(part.c_str(),"wb"),std::fclose);
    if (!dest) return false;
    bool ok=streamPayload(p,dest.get());
    ok=fclose(dest.release())==0 && ok;
    CiaMetadata meta{};
    std::string error;
    ok=ok && InspectCiaFileMetadata(part,meta,error) && meta.fileSize==p.size &&
        meta.titleId==title && meta.titleVersion==p.build && aura_atomic_replace_file(part.c_str(),output);
    if (!ok) std::remove(part.c_str());
    return ok;
}
#ifdef __3DS__
bool installed(uint16_t& build) {
    AM_TitleInfo info{};
    u64 id=title;
    if (R_FAILED(AM_GetTitleInfo(MEDIATYPE_SD,1,&id,&info)) || info.titleID!=title) return false;
    build=info.version;
    return true;
}
bool runningNative() {
    u64 id=0;
    return !envIsHomebrew() && R_SUCCEEDED(APT_GetProgramID(&id)) && id==title;
}
bool record(const char* state,unsigned current,unsigned target) {
    std::string row=std::string("AURADEV1 ")+state+" "+std::to_string(current)+" "+std::to_string(target)+"\n";
    return aura_atomic_write_bytes(receipt,row.data(),row.size());
}
void reportBoot(unsigned build) {
    uint16_t actual=0;
    if (!runningNative() || !installed(actual) || actual!=build) return;
    mkdir("sdmc:/_aura",0755);
    mkdir(dir,0755);
    char state[24]{};
    unsigned previous=0,target=0;
    File f(fopen(receipt,"rb"),std::fclose);
    char row[64]{};
    const size_t bytes=f ? fread(row,1,sizeof(row)-1,f.get()) : 0;
    if (bytes && feof(f.get()) && !ferror(f.get()) &&
        sscanf(row,"AURADEV1 %23s %5u %5u",state,&previous,&target)==3 &&
        previous<=UINT16_MAX && target<=UINT16_MAX &&
        std::string(row,bytes)==std::string("AURADEV1 ")+state+" "+std::to_string(previous)+" "+std::to_string(target)+"\n") {
        if (previous==build && !strcmp(state,"running") && target==build) return;
        if (target>build && (!strcmp(state,"installing") || !strcmp(state,"restart") || !strcmp(state,"recovery"))) {
            f.reset();
            if (strcmp(state,"recovery")) record("recovery",build,target);
            return;
        }
    }
    f.reset();
    record("running",build,build);
}
#endif
}
