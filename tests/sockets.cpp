// Adapt only platform APIs. Exercise send_stream_until on a nonblocking local pipe.
#include <arpa/inet.h>
#include <netdb.h>
#include <netinet/tcp.h>
#include <sys/ioctl.h>
#include <unistd.h>
#include <cerrno>
#include <cassert>
#include <vector>
#include <thread>
using SOCKET=int;
using BOOL=int;
using WORD=unsigned short;
struct WSAData {};
constexpr int INVALID_SOCKET=-1, SOCKET_ERROR=-1, TRUE=1;
constexpr int WSAETIMEDOUT=ETIMEDOUT, WSAECONNABORTED=ECONNABORTED;
constexpr int WSAECONNRESET=ECONNRESET, WSAEWOULDBLOCK=EWOULDBLOCK, WSAEINPROGRESS=EINPROGRESS;
int WSAStartup(WORD,WSAData*){return 0;}
int WSAGetLastError(){return errno;}
void WSASetLastError(int error){errno=error;}
int win_select(int,fd_set* r, fd_set* w,fd_set* e,timeval* t){
    return select(FD_SETSIZE,r,w,e,t);
}
int win_getsockopt(int s,int level,int opt,char* data,int* len){
    // Pipes have no SO_ERROR. Simulate a healthy writable socket.
    assert(level==SOL_SOCKET && opt==SO_ERROR && *len==sizeof(int));
    *reinterpret_cast<int*>(data)=0;
    return 0;
}
#define MAKEWORD(a,b) 0
#define closesocket close
#define gai_strerrorA gai_strerror
#define ioctlsocket ioctl
#define send(fd,data,len,flags) static_cast<int>(write(fd,data,len))
#define select win_select
#define getsockopt win_getsockopt
#include "server.cpp"
#undef send
#undef select
#undef getsockopt

int main(){
    using namespace std::chrono;
    int pair[2];
    assert(pipe(pair)==0);
    std::swap(pair[0],pair[1]);
    int on=1;
    assert(ioctl(pair[0],FIONBIO,&on)==0);
    std::vector<char> image(2880*2880*2,'A');
    auto start=StreamClock::now();
    auto deadline=start+milliseconds(150);
    assert(send_stream_until(pair[0],"12345678",8,deadline));
    assert(!send_stream_until(pair[0],image.data(),image.size(),deadline));
    assert(errno==ETIMEDOUT);
    auto elapsed=duration_cast<milliseconds>(StreamClock::now()-start).count();
    assert(elapsed>=140 && elapsed<1000);
    assert(!send_stream_until(pair[0],"Z",1,deadline) && errno==ETIMEDOUT);
    std::cout<<"Stopped reader: 150ms budget expired after "<<elapsed<<"ms"<<std::endl;
    close(pair[0]);close(pair[1]);

    assert(pipe(pair)==0);
    std::swap(pair[0],pair[1]);
    assert(ioctl(pair[0],FIONBIO,&on)==0);
    std::vector<char> received(image.size());
    for(size_t i=0;i<image.size();++i) image[i]=static_cast<char>(i%251);
    std::thread reader([&]{
        size_t pos=0;
        while(pos<received.size()){
            auto n=read(pair[1],received.data()+pos,received.size()-pos);
            assert(n>0);
            pos+=n;
        }
    });
    assert(send_stream_until(pair[0],image.data(),image.size(),StreamClock::now()+seconds(2)));
    reader.join();
    assert(received==image);
    close(pair[0]);close(pair[1]);
    std::cout<<"Partial writes: 16588800 bytes verified"<<std::endl;
}
