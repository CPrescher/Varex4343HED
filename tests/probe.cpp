#include "fake.h"
#include "varex.cpp"
#include "handle.cpp"
#include "train_info.cpp"
#include <deque>
#include <sstream>
#include <iomanip>
#include <fstream>
#include <future>

std::promise<void> *entered;
std::future<void> *release_callback;
void pause_callback(){
    entered->set_value();
    release_callback->wait();
}

struct TestLog : public plog::IAppender {
    std::mutex lock;
    std::string health;
    void write(const plog::Record& r) override {
        std::string message=r.getMessage();
        if(message.find(" health=")!=std::string::npos){
            std::lock_guard<std::mutex> guard(lock);
            health=message;
        }
    }
};

// Feed complete synthetic serial packets to the production validation/filter loop.
std::deque<std::string> packets;
HANDLE open_port(LPCWSTR){return &packets;}
bool set_dcb(HANDLE,DCB*){return true;}
void close_port(HANDLE){}
SerialStatus align_to_start(HANDLE,size_t){
    if (!packets.empty()) return SerialStatus::Ok;
    TrainUSB::g_running=false;
    return SerialStatus::Timeout;
}
SerialStatus read_until_etx(HANDLE,std::string& p,size_t){
    p=packets.front(); packets.pop_front();return SerialStatus::Ok;
}
void packet(int64_t id){
    std::ostringstream s;
    s<<std::hex<<std::setw(16)<<std::setfill('0')<<id<<"00000000ff";
    packets.push_back(s.str());
}

// Each fake target has its own sound or stalled transfer path.
struct Receiver {
    std::mutex m;
    std::condition_variable cv;
    bool held=false, inside=false, timeout_next=false;
    int64_t header=0;
    std::vector<std::pair<int64_t,WORD>> frames;
    void wait(size_t n, bool blocked=false){
        std::unique_lock<std::mutex> l(m);
        bool ok=cv.wait_for(l,std::chrono::seconds(3),[&]{
            return frames.size()>=n && (!blocked || inside);
        });
        assert(ok);
    }
    void hold(bool on){
        std::lock_guard<std::mutex> l(m);held=on;cv.notify_all();
    }
} rx[3];
std::atomic<int> connects{0};
SOCKET connect_to_server(const char* addr,const char*, StreamDeadline){++connects;return std::stoi(addr);}
std::string get_client_ip(SOCKET){return "local";}
bool is_socket_closed_by_peer(SOCKET){return false;}
int send(SOCKET s,const char* data,int n,int){
    auto& r=rx[s];
    std::unique_lock<std::mutex> l(r.m);
    if (n==8) std::memcpy(&r.header,data,8);
    else if (side>1 && n==8*1024*1024) return n;
    else {
        assert(n==2 || n==int(2*side*side)-8*1024*1024);
        r.inside=true;r.cv.notify_all();
        r.cv.wait(l,[&]{return !r.held;});
        r.inside=false;
        if(r.timeout_next){
            r.timeout_next=false;
            return SOCKET_ERROR;
        }
        WORD pix;std::memcpy(&pix,data,2);
        r.frames.emplace_back(r.header,pix);r.cv.notify_all();
    }
    return n;
}
bool send_all(SOCKET s,const char* data,size_t n){
    return send(s,data,static_cast<int>(n),0)==static_cast<int>(n);
}
bool send_stream_until(SOCKET s,const char* data,size_t n,StreamDeadline deadline){
    while(n){
        assert(StreamClock::now()<deadline);
        int written=send(s,data,static_cast<int>(std::min(n,size_t(8*1024*1024))),0);
        if(written<=0) return false;
        data+=written;
        n-=written;
    }
    return true;
}

void frame(unsigned i,unsigned slot,WORD value){
    auto& h=hw[i];
    assert(h.acquiring);
    h.slot=slot;
    static_cast<varex::Detector*>(h.data)->acqbuffP[(slot-1)*side*side]=value;
    varex::frame_callback(&h);
}
void show_memory(const char* stage, int frames){
    std::ifstream status("/proc/self/status");
    std::string line;
    while(std::getline(status,line)){
        if(line.find("VmRSS:")==0)
            std::cout<<stage<<" frames per camera="<<frames<<", connects="<<connects
                     <<", "<<line<<std::endl;
    }
}
void memory_check(unsigned dimension,int count){
    side=dimension;
    TrainUSB::g_current_train_id=0;
    connects=0;
    for(auto& r:rx) r.frames.clear();
    show_memory("before",0);
    auto devices=varex::get_detectors(true);
    for(int i=0;i<2;++i) devices[i]->set_streaming_target(std::to_string(i),"1");
    std::cout<<"side="<<side<<" frame bytes="<<2*side*side
             <<" job bytes="<<sizeof(varex::FrameJob)<<std::endl;
    show_memory("allocated",0);
    for(int j=1;j<=count;++j){
        TrainUSB::g_current_train_id=1000000+j;
        for(int i=0;i<2;++i) frame(i,(j-1)%50+1,j);
        for(int i=0;i<2;++i){
            rx[i].wait(1);
            std::lock_guard<std::mutex> l(rx[i].m);
            assert(rx[i].frames.size()==1 && rx[i].frames[0].first==999999+j);
            rx[i].frames.clear();
        }
        if(j%(count/5)==0) show_memory("sending",j);
    }
    devices.clear();
    assert(connects==count*2);
    show_memory("released",count);
}
int main(int argc,char** argv){
    if(argc>1 && std::string(argv[1])=="memory"){
        memory_check(2880,500);
        memory_check(1,100000);
        return 0;
    }
    using namespace varex;
    TestLog log;
    plog::init(plog::info,&log);
    auto d=get_detectors();
    assert(d.size()==2 && d[0]->handle!=d[1]->handle);
    d[0]->set_streaming_target("0","1");
    d[1]->set_streaming_target("1","1");
    auto& tick=TrainUSB::g_current_train_id;
    tick=1000;
    frame(0,1,1);frame(1,1,1);
    rx[0].wait(1);rx[1].wait(1);
    assert(rx[0].frames.front().first==999 && rx[1].frames.front().first==999);
    // Two callbacks straddle a train tick once. All subsequent snapshots coincide.
    tick=1001;frame(0,2,2);
    tick=1002;frame(1,2,2);
    for(int i=0;i<100;++i){
        tick=1002+i;
        frame(0,(i+2)%50+1,i+3);frame(1,(i+2)%50+1,i+3);
        rx[0].wait(i+3);rx[1].wait(i+3);
        assert(rx[0].frames.back().first==1001+i && rx[1].frames.back().first==1002+i);
    }
    std::cout<<"Skew after 100 subsequent equal clock samples: "<<rx[0].frames.back().first<<" vs "<<rx[1].frames.back().first<<std::endl;
    d[1]->stop_acquisition();d[1]->start_acquisition();
    tick=1102;frame(1,1,103);rx[1].wait(103);
    assert(rx[1].frames.back().first==1102);
    std::cout<<"Stop/start retained lead: "<<rx[1].frames.back().first<<" vs expected "<<tick-1<<std::endl;

    // Callback silence is injected. A normal start request is ignored.
    hw[1].acquiring=false;
    auto starts=hw[1].starts;
    std::this_thread::sleep_for(std::chrono::milliseconds(3050));
    d[1]->log_health();
    assert(log.health.find("no callbacks")!=std::string::npos);
    handle_command(0,&d,"det:1:start_acquisition");
    assert(d[1]->get_status()==AcquisitionState::Collecting && hw[1].starts==starts);
    std::cout<<"Simulated lost acquisition: status Collecting, additional SDK starts = 0"<<std::endl;
    auto peer_starts=hw[0].starts;
    hw[1].fail_abort=true;
    handle_command(0,&d,"det:1:restart_acquisition");
    assert(hw[1].starts==starts);
    hw[1].fail_abort=false;
    handle_command(0,&d,"det:1:restart_acquisition");
    assert(hw[1].acquiring && hw[1].starts==starts+1 && hw[0].starts==peer_starts);
    std::cout<<"Explicit single-detector restart and abort failure handling passed"<<std::endl;
    hw[1].fail_ready=true;
    tick=1104;frame(1,1,105);rx[1].wait(104);
    assert(d[1]->get_status()==AcquisitionState::Collecting);
    std::cout<<"SetReady returned an error: status still Collecting"<<std::endl;
    hw[1].fail_ready=false;

    // Block one receiver, fill its queue, then retarget while a send is pending.
    rx[1].hold(true);
    tick=1105;frame(1,2,106);rx[1].wait(104,true);
    for(int i=0;i<60;++i){
        tick=1106+i;
        frame(0,(i+2)%50+1,i+107);frame(1,(i+2)%50+1,i+107);
        rx[0].wait(103+i);
    }
    assert(rx[1].frames.size()==104);
    d[1]->log_health();
    assert(log.health.find("queued=46 overruns=14")!=std::string::npos);
    assert(log.health.find("ready_errors=1")!=std::string::npos);
    d[1]->set_streaming_target("2","1");
    rx[1].hold(false);
    tick=1166;frame(1,13,167);rx[2].wait(1);
    assert(rx[2].frames.size()==1 && rx[2].frames[0].second==167);
    std::cout<<"Peer sent 60/60 and retarget flushed all stale jobs"<<std::endl;

    // A held sender and discontinuous DMA slots must not relabel old jobs.
    rx[2].hold(true);
    tick=1167;frame(1,14,168);rx[2].wait(1,true);
    tick=1168;frame(1,15,169);
    tick=1169;frame(1,49,170);
    tick=1170;frame(1,1,171);
    tick=1171;frame(1,15,172);
    rx[2].hold(false);rx[2].wait(5);
    assert(rx[2].frames[2].second==170 && rx[2].frames[4].second==172);
    std::cout<<"Reused slot dropped its old job"<<std::endl;

    // One timeout loses one frame, never continues a partial message on the old socket.
    auto before=connects.load();
    {
        std::lock_guard<std::mutex> l(rx[2].m);
        rx[2].timeout_next=true;
    }
    tick=1172;frame(1,16,173);
    tick=1173;frame(1,17,174);
    rx[2].wait(6);
    assert(rx[2].frames[5].second==174 && connects==before+1);
    std::cout<<"Sender timeout caused one reconnect and resumed with next frame"<<std::endl;
    d[1]->log_health();
    assert(log.health.find("failed=1")!=std::string::npos);
    assert(log.health.find("discarded=46")!=std::string::npos);
    std::cout<<log.health<<std::endl;

    rx[2].hold(true);
    tick=1174;frame(1,18,175);rx[2].wait(6,true);
    tick=1175;frame(1,19,176);
    handle_command(0,&d,"det:1:restart_acquisition");
    rx[2].hold(false);
    tick=1176;frame(1,1,177);rx[2].wait(8);
    assert(rx[2].frames[7].second==177);
    std::cout<<"Restart discarded queued work from previous acquisition"<<std::endl;
    // Pause the callback both before context lookup and during slot lookup.
    for(auto hook : {&before_context_read, &before_slot_read}){
        std::promise<void> arrived, resume;
        auto released=resume.get_future();
        entered=&arrived;
        release_callback=&released;
        *hook=pause_callback;
        auto prior_ready=hw[1].ready_calls;
        auto prior_starts=hw[1].starts;
        std::thread delayed([]{ frame(1,2,178); });
        arrived.get_future().wait();
        auto restart=std::async(std::launch::async,[&]{ d[1]->restart_acquisition(); });
        const auto limit=StreamClock::now()+std::chrono::seconds(3);
        for(;;){
            {
                std::lock_guard<std::mutex> l(callbacks_mutex);
                if(!callbacks.at(d[1]->handle).accepting) break;
            }
            assert(StreamClock::now()<limit);
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        assert(restart.wait_for(std::chrono::milliseconds(10))==std::future_status::timeout);
        resume.set_value();
        delayed.join();
        restart.get();
        *hook=nullptr;
        assert(hw[1].starts==prior_starts+1 && hw[1].ready_at_start==prior_ready+1);
        assert(d[1]->buff_ind==0);
    }
    tick=1177;frame(1,1,179);rx[2].wait(9);
    assert(rx[2].frames[8].first==1176 && rx[2].frames[8].second==179);
    std::cout<<"Restart waited for both delayed callbacks through SetReady"<<std::endl;
    rx[2].hold(true);
    tick=1178;frame(1,2,180);rx[2].wait(9,true);
    tick=1179;frame(1,3,181);
    d[1]->set_streaming_target("2","1");
    rx[2].hold(false);
    rx[2].wait(11);
    assert(rx[2].frames[10].second==181);
    std::cout<<"Same-target reconnect preserved the pending frame"<<std::endl;
    d.clear();
    Detector a,b;
    tick=0;
    assert(a.resolve_frame_train_id(0)==0);
    packet(2000);packet(2001);packet(2018); // within +20, no CRC check
    TrainUSB::g_running=true;TrainUSB::update_train_info_loop(L"fake");
    assert(tick==2018);
    assert(a.resolve_frame_train_id(tick)==2017);
    for(int i=0;i<100;++i) a.resolve_frame_train_id(tick);
    std::cout<<"Serial loop ended at "<<tick<<", 100 more callbacks advanced ID to "<<a.resolve_frame_train_id(0)-1<<std::endl;
    assert(b.resolve_frame_train_id(1000)==999);
    for(int i=0;i<10000;++i) assert(b.resolve_frame_train_id(1001+i)==1000+i);
    std::cout<<"Steady train sequence: 10000/10000 correct"<<std::endl;
}
