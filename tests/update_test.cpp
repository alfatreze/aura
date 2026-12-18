#include "aura3ds/update.hpp"
#include "aura3ds/cia_installer.hpp"
#include <cassert>
#include <filesystem>
#include <fstream>
#include <iostream>
using namespace aura3ds::update;
static void transactionChecks() {
    using namespace aura3ds;
    const std::string ledger = "transaction.json";
    constexpr uint64_t other = 0x0004000001234000ULL;
    assert(!BeginCiaInstallTransaction(title,{title},ledger));
    assert(!std::filesystem::exists(ledger));
    assert(!UpdateCiaInstallTxPhase("WRITING",title,ledger));
    assert(BeginCiaInstallTransaction(title,{other},ledger));
    assert(!UpdateCiaInstallTxPhase("WRITING",other,ledger));
    assert(UpdateCiaInstallTxPhase("WRITING",title,ledger));
    assert(!BeginCiaInstallTransaction(title,{title},ledger));
    CiaInstallTxLedger stored;
    assert(LoadCiaInstallTxLedger(stored,ledger));
    assert(stored.phase=="WRITING" && stored.activeTitleId==title);
    assert(stored.preExistingPendingTitleIds==std::vector<uint64_t>{other});
    assert(FinishOrCancelCiaInstallTransaction(title,false,ledger));
    // The old AM transaction has disappeared. Its old exclusions must not
    // prevent clean ownership of a future install.
    assert(BeginCiaInstallTransaction(other,{},ledger));
    assert(LoadCiaInstallTxLedger(stored,ledger));
    assert(stored.preExistingPendingTitleIds.empty());
    assert(stored.ownedPendingTitleIds==std::vector<uint64_t>{other});
    std::filesystem::remove(ledger);
    assert(!UpdateCiaInstallTxPhase("FINISHING",other,ledger));
    for (const char* damaged : {
            R"({"schemaVersion":2,"ownedPendingTitleIds":[]})",
            R"({"ownedPendingTitleIds":[],"ownedPendingTitleIds":["0004000001234000"]})",
            R"({"ownedPendingTitleIds":["0004000001234000",]})"}) {
        std::ofstream(ledger) << damaged;
        assert(!LoadCiaInstallTxLedger(stored,ledger));
        assert(!BeginCiaInstallTransaction(title,{},ledger));
    }
}
int main(int argc,char** argv) {
    transactionChecks();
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
    if (p.build<UINT16_MAX) assert(!newest(p.build+1,selection,invalid) && !invalid);
    for (size_t offset:{size_t(0),size_t(16),size_t(88),size_t(273),size_t(bytes-1)}) {
        std::filesystem::copy_file(argv[1],sources[1],std::filesystem::copy_options::overwrite_existing);
        std::fstream f(sources[1],std::ios::in|std::ios::out|std::ios::binary);
        f.seekg(offset); int ch=f.get(); f.seekp(offset); f.put(char(ch^1)); f.close();
        Package changed;
        if (offset<512) assert(!inspect(sources[1],changed));
        else assert(inspect(sources[1],changed) && !extract(changed,"test.cia"));
    }
    assert(std::filesystem::file_size("test.cia")==p.size);
    assert(!std::filesystem::exists("test.cia.part"));
    std::filesystem::remove(sources[0]);
    assert(!newest(0,selection,invalid) && invalid);
    std::filesystem::copy_file(argv[1],sources[2]);
    assert(newest(0,selection,invalid) && invalid && selection.path==sources[2]);
    std::filesystem::copy_file(argv[1],sources[0]);
    std::filesystem::resize_file(sources[1],bytes-1);
    assert(!inspect(sources[1],selection));
    assert(newest(0,selection,invalid) && invalid && selection.path==sources[0]);
    std::cout<<"CIA ownership, signed update, fallback, corruption, truncation and downgrade checks passed.\n";
}
