// Independent OpenSSL-backed host fixture for the actual receiver state machine.
// Always invoke from a temporary synthetic SD root.
#define AURA_SECURE_HOST 1
#include "../source/secure_air.cpp"
#include <csignal>
int main() {
    using namespace aura3ds;
    signal(SIGPIPE,SIG_IGN);
    if (!regular("./.fixture"))return 1;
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
    for(int i=0;i<2;++i){
        int peer=accept(fd,nullptr,nullptr);
        if(peer<0)return 3;
        Session(peer,stop,clockMs()+30000,2).run(key);
        close(peer);
    }
    close(fd);
    return 0;
}
