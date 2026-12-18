#ifdef __3DS__
#include "aura3ds/update.hpp"
#include "aura3ds/launcher.hpp"
#include "aura3ds/push_protocol.hpp"
#include "aura/aura_atomic_fs.h"
#include <3ds.h>
#include <curl/curl.h>
#include <sys/stat.h>

namespace aura3ds::update {
bool prepareHandoff(const Package& package,std::string& error) {
    constexpr u64 hostId=0x000400000D921E00ULL;
    u64 host=hostId;
    AM_TitleInfo info{};
    if (!runningNative() || !DetectLumaHbldr() ||
        R_FAILED(AM_GetTitleInfo(MEDIATYPE_SD,1,&host,&info)) || info.titleID!=host) {
        error="Homebrew Launcher unavailable. Use FBI and Aura.cia.";
        return false;
    }
    const char* source="romfs:/AuraUpdate.3dsx";
    const char* target="sdmc:/_aura/update/helper.3dsx";
    std::array<uint8_t,32> a{},b{};
    uint64_t n=0,m=0;
    Package checked;
    if (!inspect(package.path.c_str(),checked) || checked.digest!=package.digest ||
        !ComputeFileSha256(source,a,n) || !n || !aura_atomic_copy_file(source,target) ||
        !ComputeFileSha256(target,b,m) || n!=m || a!=b) {
        error="Cannot prepare updater. Check SD storage.";
        return false;
    }
    TitleEntry entry{};
    entry.platform=PlatformKind::Homebrew;
    entry.homebrewPath=target;
    return PrepareLaunchTitle(entry,error);
}

struct Download {
    FILE* file;
    size_t written=0;
    bool stopped=false;
};
static size_t receive(char* data,size_t n,size_t count,void* context) {
    auto& d=*static_cast<Download*>(context);
    if (!n || count>(limit-d.written)/n) return 0;
    auto done=fwrite(data,1,n*count,d.file);
    d.written+=done;
    return done;
}
static int progress(void* context,curl_off_t,curl_off_t,curl_off_t,curl_off_t) {
    auto& d=*static_cast<Download*>(context);
    hidScanInput();
    d.stopped=!aptMainLoop() || (hidKeysDown() & KEY_B);
    return d.stopped;
}
bool download(std::string& error) {
    const char* tmp="sdmc:/_aura/update/web.part";
    mkdir("sdmc:/_aura",0755);
    mkdir(dir,0755);
    Download d{fopen(tmp,"wb")};
    if (!d.file) {error="Check SD free space.";return false;}
    CURL* c=curl_easy_init();
    bool ok=c!=nullptr;
    auto opt=[&](CURLoption key,auto value) { if (ok) ok=curl_easy_setopt(c,key,value)==CURLE_OK; };
    opt(CURLOPT_URL,"https://github.com/alfatreze/aura-lens/releases/download/DEV/Aura.aup");
    opt(CURLOPT_USERAGENT,"Aura-3DS-DEV/1");
    opt(CURLOPT_FOLLOWLOCATION,1L);
    opt(CURLOPT_MAXREDIRS,4L);
    opt(CURLOPT_PROTOCOLS_STR,"https");
    opt(CURLOPT_REDIR_PROTOCOLS_STR,"https");
    opt(CURLOPT_SSL_VERIFYPEER,1L);
    opt(CURLOPT_SSL_VERIFYHOST,2L);
    opt(CURLOPT_CAINFO,"romfs:/cacert.pem");
    opt(CURLOPT_CONNECTTIMEOUT,12L);
    opt(CURLOPT_TIMEOUT,120L);
    opt(CURLOPT_FAILONERROR,1L);
    opt(CURLOPT_MAXFILESIZE_LARGE,static_cast<curl_off_t>(limit));
    opt(CURLOPT_WRITEFUNCTION,receive);
    opt(CURLOPT_WRITEDATA,&d);
    opt(CURLOPT_NOPROGRESS,0L);
    opt(CURLOPT_XFERINFOFUNCTION,progress);
    opt(CURLOPT_XFERINFODATA,&d);
    long status=0;
    ok=ok && curl_easy_perform(c)==CURLE_OK &&
        curl_easy_getinfo(c,CURLINFO_RESPONSE_CODE,&status)==CURLE_OK && status==200;
    if (c) curl_easy_cleanup(c);
    ok=fclose(d.file)==0 && ok;
    Package incoming;
    uint16_t current=0;
    if (!ok) error=d.stopped?"Update check cancelled.":"Cannot reach DEV release. Try Lens.";
    else if (!inspect(tmp,incoming) || !installed(current)) error="Update could not be verified.";
    else if (incoming.build<=current) error="No newer DEV build available.";
    else if (!verifyPayload(incoming)) error="Download damaged. Try again.";
    else {
        Package existing;
        if (inspect(sources[2],existing) && existing.build>incoming.build && verifyPayload(existing)) error="Newer update already on SD.";
        else if (!aura_atomic_replace_file(tmp,sources[2])) error="Unable to save update.";
        else error.clear();
    }
    std::remove(tmp);
    return error.empty();
}
}
#endif
