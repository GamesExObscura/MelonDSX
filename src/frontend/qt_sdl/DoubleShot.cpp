// SPDX-License-Identifier: GPL-3.0-or-later
#include "DoubleShot.h"
#include "DoubleShotLayout.h"
#include "DoubleShotAudio.h"
#include "DoubleShotMicrophone.h"
#include "PrivateGamePadHost.h"
#include "GamePadDeviceChoiceQt.h"
#include <QTemporaryDir>
#include "EmuInstance.h"
#include "EmuThread.h"
#include "Screen.h"
#include "AllyLan.h"
#include "LinkCamera.h"
#include "LinkMic.h"
#include <windows.h>
#include <wincrypt.h>
#include <bcrypt.h>
#include <compressapi.h>
#include <QAction>
#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QHostAddress>
#include <QImage>
#include <QMenu>
#include <QMessageBox>
#include <QNetworkInterface>
#include <QSettings>
#include <QTimer>
#include <QUdpSocket>
#include <algorithm>
#include <atomic>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstring>
#include <deque>
#include <memory>
#include <limits>
#include <mutex>
#include <thread>

namespace DoubleShot {
namespace wire=gamepad::ally;
namespace {
using Clock=std::chrono::steady_clock;
std::atomic_bool linked{},active{};
std::atomic_int screen_rotation{};
std::atomic_bool physical_fill{};
std::atomic_uint64_t rumble_until{};
EmuInstance* owner{};
std::atomic<SDL_JoystickID> joystick_id{-1};
SDL_Joystick* virtual_pad{};
std::atomic<SDL_JoystickID> previous_controller{-1};
std::function<void()> home_action;
std::jthread worker;
std::mutex mutex;
wire::Bytes latest_input;
Clock::time_point input_time{},video_due{};
std::shared_ptr<std::array<uint32_t,320*240>> picture;
AudioQueue audio;
MicrophoneStream microphone;
std::mutex microphone_mutex;
std::atomic_uint64_t received_inputs{},sent_frames{},sent_audio{};

QString Code(QSettings& settings) {
    const auto sealed=QByteArray::fromBase64(settings.value("DoubleShot/Key").toByteArray());
    if(!sealed.isEmpty()) {
        DATA_BLOB input{DWORD(sealed.size()),reinterpret_cast<BYTE*>(const_cast<char*>(sealed.data()))},out{};
        if(!CryptUnprotectData(&input,nullptr,nullptr,nullptr,nullptr,CRYPTPROTECT_UI_FORBIDDEN,&out))
            throw std::runtime_error("Cannot read this Windows account's Double Shot key");
        const QByteArray code(reinterpret_cast<const char*>(out.pbData),out.cbData);
        SecureZeroMemory(out.pbData,out.cbData);LocalFree(out.pbData);
        wire::ParseKey(code.toStdString());return QString::fromLatin1(code);
    }
    std::array<BYTE,16> random{};
    if(BCryptGenRandom(nullptr,random.data(),random.size(),BCRYPT_USE_SYSTEM_PREFERRED_RNG)<0)
        throw std::runtime_error("Cannot generate pairing key");
    const auto code=QByteArray(reinterpret_cast<const char*>(random.data()),random.size()).toHex().toUpper();
    DATA_BLOB input{DWORD(code.size()),reinterpret_cast<BYTE*>(const_cast<char*>(code.data()))},out{};
    if(!CryptProtectData(&input,L"Double Shot melonDSX",nullptr,nullptr,nullptr,CRYPTPROTECT_UI_FORBIDDEN,&out))
        throw std::runtime_error("Cannot save pairing key");
    settings.setValue("DoubleShot/Key",QByteArray(reinterpret_cast<const char*>(out.pbData),out.cbData).toBase64());
    LocalFree(out.pbData);settings.sync();
    if(settings.status()!=QSettings::NoError)throw std::runtime_error("Cannot save Double Shot settings");
    return QString::fromLatin1(code);
}
std::string Address() {
    const auto test=qEnvironmentVariable("DOUBLE_SHOT_BIND");
    if(!test.isEmpty())return test.toStdString();
    if(physical_fill)return doubleshot::desktop::Addresses[2];
    const auto privateAddress=[](quint32 ip){return (ip>>24)==10||(ip>>20)==0xac1||(ip>>16)==0xc0a8;};
    // UDP connect selects the default-route address without sending a datagram.
    QUdpSocket route;route.connectToHost(QHostAddress("192.0.2.1"),9);
    if(route.waitForConnected(50)&&privateAddress(route.localAddress().toIPv4Address()))
        return route.localAddress().toString().toStdString();
    for(const auto& adapter:QNetworkInterface::allInterfaces()) {
        if(!(adapter.flags()&QNetworkInterface::IsUp)||(adapter.flags()&QNetworkInterface::IsLoopBack))continue;
        for(const auto& entry:adapter.addressEntries()){
            const auto ip=entry.ip().toIPv4Address();
            if(privateAddress(ip))return entry.ip().toString().toStdString();
        }
    }
    throw std::runtime_error("No home-network IPv4 address found");
}
unsigned U16(const wire::Bytes& b,unsigned p){return b[p]|(unsigned(b[p+1])<<8);}
void Clear(){
    linked=false;rumble_until=0;
    {std::lock_guard lock(mutex);latest_input.clear();input_time={};picture.reset();}
    audio.Clear();
    {std::lock_guard lock(microphone_mutex);microphone.Reset();}
    gamepad::link_mic::HostBuffer.Clear();gamepad::link_camera::HostInbox.Clear();
}
// SDL schedules the matching stop callback using the game's requested duration.
int Rumble(void*,Uint16 low,Uint16 high){rumble_until=(low||high)?std::numeric_limits<uint64_t>::max():0;return 0;}
void AttachController(){
    if(virtual_pad)return;
    SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS,"1");
    SDL_VirtualJoystickDesc descriptor{};descriptor.version=SDL_VIRTUAL_JOYSTICK_DESC_VERSION;descriptor.type=SDL_JOYSTICK_TYPE_GAMECONTROLLER;
    descriptor.naxes=6;descriptor.nbuttons=15;descriptor.name="Double Shot";descriptor.Rumble=Rumble;
    const auto index=SDL_JoystickAttachVirtualEx(&descriptor);
    if(index<0)throw std::runtime_error(SDL_GetError());
    virtual_pad=SDL_JoystickOpen(index);if(!virtual_pad){SDL_JoystickDetachVirtual(index);throw std::runtime_error(SDL_GetError());}
    joystick_id=SDL_JoystickInstanceID(virtual_pad);
    char guid[33]{};SDL_JoystickGetGUIDString(SDL_JoystickGetGUID(virtual_pad),guid,sizeof(guid));
    const auto mapping=std::string(guid)+",Double Shot,a:b0,b:b1,x:b2,y:b3,back:b4,guide:b5,start:b6,leftstick:b7,rightstick:b8,leftshoulder:b9,rightshoulder:b10,dpup:b11,dpdown:b12,dpleft:b13,dpright:b14,leftx:a0,lefty:a1,rightx:a2,righty:a3,lefttrigger:a4,righttrigger:a5,platform:Windows,";
    if(SDL_GameControllerAddMapping(mapping.c_str())<0)throw std::runtime_error(SDL_GetError());
    SDL_JoystickSetVirtualAxis(virtual_pad,4,-32768);
    SDL_JoystickSetVirtualAxis(virtual_pad,5,-32768);
}
// Connection credentials are kept separately from local hosting consent.
// Older versions also set Enabled when another installation opened a receiver.
enum class Device { Off, Handheld, GamePad };
Device DeviceFromName(const QString& name) {
    if(name=="handheld")return Device::Handheld;
    if(name=="gamepad")return Device::GamePad;
    return Device::Off;
}
Device LoadDevice(QSettings& settings){
    return DeviceFromName(settings.value("DoubleShot/Device").toString());
}
void SaveDevice(QSettings& settings,Device device){
    settings.setValue("DoubleShot/Device",device==Device::GamePad?"gamepad":
                      device==Device::Handheld?"handheld":"off");
    settings.setValue("DoubleShot/Enabled",device!=Device::Off);
    settings.sync();
    if(settings.status()!=QSettings::NoError)
        throw std::runtime_error("Could not save the device choice in melonDSX-DoubleShot.ini.");
}
bool OutputReady(bool physical,const wire::Bytes& report) {
    // A connected desktop receiver can be waiting for the C5 or GamePad.
    return !physical || (report.size()==128 && report[116]=='D' && report[117]=='S' &&
                         report[118]==1 && (report[119]&0x08));
}
void Start(QSettings& settings,Device device,bool show_pairing=false) {
    if(worker.joinable()||device==Device::Off)return;
    physical_fill=device==Device::GamePad;
    const auto bind=Address();
    const auto test=qEnvironmentVariable("DOUBLE_SHOT_LOOPBACK_CODE");
    const auto key=wire::ParseKey((test.isEmpty()?Code(settings):test).toStdString());
    auto host=std::make_unique<wire::Host>(bind,key);
    qInfo("Double Shot melonDSX listening on %s:%u",bind.c_str(),wire::Port);
    if(test.isEmpty()&&physical_fill){
        doubleshot::desktop::SetMode(2,true);
        doubleshot::desktop::RegisterApplication(2);doubleshot::desktop::Publish(2,Code(settings).toStdString());
        if(!doubleshot::desktop::OpenReceiver(show_pairing))throw std::runtime_error("DoubleShot GamePad Edition was not found. Place its release folder beside the emulator folder, or run its firmware installer once.");
    }
    worker=std::jthread([host=std::move(host)](std::stop_token stop){
        COMPRESSOR_HANDLE compressor{};CreateCompressor(COMPRESS_ALGORITHM_XPRESS,nullptr,&compressor);
        bool previous_active=false,announced=false;
        auto last_output=Clock::time_point{};
        try{
            while(!stop.stop_requested()){
                host->Poll(true);
                if(!host->Ready()){
                    announced=false;
                    if(linked)Clear();
                    std::this_thread::sleep_for(std::chrono::milliseconds(2));continue;
                }
                if(!announced){
                    const uint8_t mode=2;
                    if(!host->Publish(wire::Type::HostMode,{&mode,1})){host->Drop();continue;}
                    announced=true;linked=!physical_fill;previous_active=!active.load();qInfo("Double Shot melonDSX paired");
                }
                auto report=host->TakeInput();
                if(physical_fill){
                    if(OutputReady(true,report)){
                        last_output=Clock::now();linked=true;
                    }else if(linked && (report.size()==128 || Clock::now()-last_output>std::chrono::milliseconds(750))){
                        Clear();
                    }
                }
                if(linked && report.size()==128){
                    std::lock_guard lock(mutex);latest_input=std::move(report);input_time=Clock::now();++received_inputs;
                }
                if(previous_active!=active){
                    const uint8_t state=active?1:0;
                    host->Publish(wire::Type::StreamState,{&state,1});previous_active=active;
                    {std::lock_guard lock(mutex);picture.reset();}
                    audio.Clear();
                }
                if(active && linked){
                    std::shared_ptr<std::array<uint32_t,320*240>> frame;
                    {
                        std::lock_guard lock(mutex);frame=std::move(picture);
                    }
                    // A Windows sleep can wake much later than 2 ms. One packet
                    // per wake caps delivery below 48 kHz and overwrites samples.
                    for(unsigned burst=0;burst<4;++burst){
                        std::array<AudioQueue::Frame,wire::PcmBytes/4> pcm{};
                        if(!audio.Pop(pcm))break;
                        std::array<uint8_t,wire::PcmBytes+1> sound{};
                        sound[0]=wire::Now()<rumble_until;
                        for(unsigned i=0;i<pcm.size();++i)for(unsigned c=0;c<2;++c){const auto s=uint16_t(pcm[i][c]);sound[1+4*i+2*c]=s;sound[2+4*i+2*c]=s>>8;}
                        if(host->Publish(wire::Type::Audio,sound))++sent_audio;
                    }
                    if(frame){
                        wire::Bytes packet(wire::BottomBytes+1);SIZE_T size=0;
                        if(compressor&&Compress(compressor,frame->data(),wire::BottomBytes,packet.data()+1,wire::BottomBytes,&size)&&size<wire::BottomBytes){packet[0]=1;packet.resize(size+1);}
                        else std::memcpy(packet.data()+1,frame->data(),wire::BottomBytes);
                        host->Publish(wire::Type::BottomScreen,packet);++sent_frames;
                    }
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(2));
            }
        }catch(const std::exception& e){qWarning("Double Shot melonDSX: %s",e.what());}
        if(compressor)CloseCompressor(compressor);
        const auto stats=audio.GetStats();
        if(const auto path=qEnvironmentVariable("DOUBLE_SHOT_AUDIO_REPORT");!path.isEmpty()){
            QFile file(path);
            if(file.open(QIODevice::WriteOnly))file.write(QString("source=%1\nplayback=%2\ngenerated=%3\nremoved=%4\ndropped=%5\nretimed=%6\npeak=%7\nnetwork_dropped=%8\n")
                .arg(stats.source).arg(stats.playback).arg(stats.generated).arg(stats.removed).arg(stats.dropped).arg(stats.retimed).arg(stats.peak).arg(host->DroppedAudio()).toUtf8());
        }
        {std::lock_guard lock(microphone_mutex);const auto mic=microphone.GetStats();
            qInfo("Double Shot mic: network_packets=%llu network_peak=%u input_samples=%llu guest_samples=%llu nonzero_samples=%llu guest_peak=%u waits=%llu stale_silence=%llu",
                  static_cast<unsigned long long>(host->MicPackets()),host->MicPeak(),static_cast<unsigned long long>(mic.input),static_cast<unsigned long long>(mic.output),static_cast<unsigned long long>(mic.nonzero),mic.peak,static_cast<unsigned long long>(mic.waits),static_cast<unsigned long long>(mic.expired));}
        Clear();
    });
}
}
bool Connected(){return linked;}
void SetScreenRotation(int rotation){if(rotation>=0&&rotation<4)screen_rotation=rotation;}
bool Owns(EmuInstance* instance){return instance==owner;}
bool IsController(SDL_Joystick* joystick){return joystick&&SDL_JoystickInstanceID(joystick)==joystick_id;}
bool IsRemoteIndex(int index){
    const auto remote=joystick_id.load();
    return remote>=0 && index>=0 && index<SDL_NumJoysticks() &&
           SDL_JoystickGetDeviceInstanceID(index)==remote;
}
bool SelectController(EmuInstance* instance,SDL_Joystick* current,int& index){
    if(!Owns(instance)||joystick_id<0)return false;
    if(!linked){
        if(!IsController(current)||previous_controller<0)return false;
        for(int i=0;i<SDL_NumJoysticks();++i)if(SDL_JoystickGetDeviceInstanceID(i)==previous_controller){index=i;previous_controller=-1;return true;}
        return false;
    }
    if(IsController(current))return false;
    if(current)previous_controller=SDL_JoystickInstanceID(current);
    for(int i=0;i<SDL_NumJoysticks();++i)if(SDL_JoystickGetDeviceInstanceID(i)==joystick_id){index=i;return true;}
    return false;
}
void Pump(){
    if(owner)active=owner->getEmuThread()->emuIsActive();
    if(!virtual_pad)return;
    wire::Bytes report;
    {std::lock_guard lock(mutex);if(linked&&Clock::now()-input_time<std::chrono::milliseconds(120))report=latest_input;}
    const unsigned buttons=report.empty()?0:(unsigned(report[2])<<8)|report[3];
    static bool home_down=false;
    const bool home=report.size()==128&&report[124]=='C'&&report[125]=='P'&&(report[127]&0x81);
    if(home&&!home_down&&home_action)home_action();
    home_down=home;
    constexpr std::array masks{0x4000u,0x8000u,0x1000u,0x2000u,4u,0u,8u,0u,0u,0x20u,0x10u,0x200u,0x100u,0x800u,0x400u};
    for(unsigned i=0;i<masks.size();++i)SDL_JoystickSetVirtualButton(virtual_pad,i,(buttons&masks[i])!=0);
    for(unsigned i=0;i<4;++i){const int value=report.empty()?0:std::clamp((int(U16(report,6+2*i))-2048)*32767/1536,-32768,32767);SDL_JoystickSetVirtualAxis(virtual_pad,i,std::clamp((i&1)?-value:value,-32768,32767));}
    SDL_JoystickSetVirtualAxis(virtual_pad,4,(buttons&0x80)?32767:-32768);
    SDL_JoystickSetVirtualAxis(virtual_pad,5,(buttons&0x40)?32767:-32768);
    if(owner&&owner->getNDS()){
        if(!report.empty()&&(report[37]&0x40)){
            const auto point=BottomScreenLayout(screen_rotation.load(),physical_fill.load()).Touch(U16(report,36)&0xfff,U16(report,38)&0xfff);
            if(point)owner->touchScreen((*point)[0],(*point)[1]);else owner->releaseScreen();
        }else owner->releaseScreen();
    }
}
bool VideoDue(){return linked&&Clock::now()>=video_due;}
void Video(const uint32_t* pixels,int width,int height,int stride,bool rgba){
    if(!pixels||width<=0||height<=0||!VideoDue())return;
    video_due=Clock::now()+std::chrono::milliseconds(33);
    auto frame=std::make_shared<std::array<uint32_t,320*240>>();
    BottomScreenLayout(screen_rotation.load(),physical_fill.load()).Render(pixels,width,height,stride,rgba,*frame);
    std::lock_guard lock(mutex);picture=std::move(frame);
}
void Audio(const int16_t* data,int frames,int rate,int playbackFrames){
    if(!linked)return;
    audio.Push(data,frames,rate,playbackFrames);
}
int Microphone(int16_t* data,int samples){
    std::lock_guard lock(microphone_mutex);
    if(!linked||!data||samples<=0){microphone.Reset();return -1;}
    return microphone.Read(gamepad::link_mic::HostBuffer,std::span(data,std::size_t(samples)));
}
float Motion(int type){
    std::lock_guard lock(mutex);
    if(!linked||latest_input.size()!=128||Clock::now()-input_time>=std::chrono::milliseconds(120)||!(latest_input[119]&1))
        return type==2?SDL_STANDARD_GRAVITY:0;
    const auto& b=latest_input;int axis=type%3;constexpr int map[]{0,2,1};
    const float sign=type<3?(axis<2?-1.f:1.f):(axis==2?-1.f:1.f);
    if(type<3){const auto v=U16(b,15+2*map[axis]);return sign*(int(v^0x8000)-0x8000)*SDL_STANDARD_GRAVITY/1024.f;}
    const unsigned offset=21+3*map[axis];const unsigned v=U16(b,offset)|(unsigned(b[offset+2])<<16);
    return sign*(int(v^0x800000)-0x800000)/4096.f;
}
void CameraUsers(int delta){gamepad::link_camera::GuestReaders.fetch_add(delta);}
bool Camera(uint32_t* out,int width,int height,bool yuv,bool flip){
    if(!linked||!out||width<=0||height<=0||width>2048||height>2048||(yuv&&(width&1)))return false;
    gamepad::link_camera::Frame frame{};if(!gamepad::link_camera::HostInbox.ReadFrame(frame,wire::Now()))return false;
    const auto pixel=[&](int x,int y){
        x=x*320/width;if(flip)x=319-x;y=y*240/height;
        const int yy=frame[y*320+x],uv=320*240+(y/2)*320+(x&~1),u=int(frame[uv])-128,v=int(frame[uv+1])-128,c=std::max(0,yy-16);
        const auto clip=[](int value){return std::clamp(value,0,255);};
        return uint32_t(clip((298*c+409*v+128)>>8)<<16|clip((298*c-100*u-208*v+128)>>8)<<8|clip((298*c+516*u+128)>>8));
    };
    if(!yuv){for(int y=0;y<height;++y)for(int x=0;x<width;++x)out[y*width+x]=pixel(x,y);}
    else for(int y=0;y<height;++y)for(int x=0;x<width;x+=2){
        const auto first=pixel(x,y),second=pixel(x+1,y);
        const auto convert=[](uint32_t p){const int r=(p>>16)&255,g=(p>>8)&255,b=p&255,yy=(r*19595+g*38470+b*7471)>>16;return std::array{yy,std::clamp(((b-yy)*32244>>16)+128,0,255),std::clamp(((r-yy)*57475>>16)+128,0,255)};};
        const auto a=convert(first),b=convert(second);out[(y*width+x)/2]=a[0]|((a[1]+b[1])/2<<8)|(b[0]<<16)|((a[2]+b[2])/2<<24);
    }
    return true;
}
namespace {
int LocalSlot(SDL_JoystickID previous,int configured){
    const int count=SDL_NumJoysticks();
    if(previous>=0){
        for(int i=0;i<count;++i)
            if(SDL_JoystickGetDeviceInstanceID(i)==previous)return i;
    }
    // A session can begin with only the keyboard, or the original pad
    // can be unplugged. Never leave input polling a deleted virtual slot.
    return configured>=0 && configured<count ? configured : 0;
}
void RefreshScreens(bool explicit_off){
    if(!owner)return;
    int windows=0;
    owner->doOnAllWindows([&](MainWindow*){++windows;});
    owner->doOnAllWindows([&](MainWindow* w){w->refreshDoubleShotLayout(explicit_off && windows==1);});
}
void DetachController(){
    if(!virtual_pad)return;
    const auto id=joystick_id.exchange(-1);
    const auto previous=previous_controller.exchange(-1);
    SDL_JoystickClose(virtual_pad);virtual_pad=nullptr;
    for(int i=0;i<SDL_NumJoysticks();++i){
        if(SDL_JoystickGetDeviceInstanceID(i)==id && SDL_JoystickIsVirtual(i)){
            SDL_JoystickDetachVirtual(i);
            break;
        }
    }
    if(owner){
        auto& cfg=owner->getLocalConfig();
        const int local=LocalSlot(previous,cfg.GetInt("JoystickID"));
        owner->setJoystick(local);
    }
}
void StopHosting(bool explicit_off=false){
    worker.request_stop();
    if(worker.joinable())worker.join();
    worker=std::jthread{};
    Clear();
    const bool had_remote=virtual_pad!=nullptr;
    if(had_remote){Pump();DetachController();}
    physical_fill=false;
    if(explicit_off && owner){
        if(!had_remote)owner->setJoystick(LocalSlot(-1,owner->getLocalConfig().GetInt("JoystickID")));
        if(owner->getNDS())owner->releaseScreen();
        RefreshScreens(true);
    }
    doubleshot::desktop::UnregisterApplication(2);
}
}
void Install(QMenu& menu,QWidget& window,EmuInstance& instance){
    if(instance.getInstanceID()!=0||owner)return;owner=&instance;
    auto* settings=new QSettings(QDir(QCoreApplication::applicationDirPath()).filePath("melonDSX-DoubleShot.ini"),QSettings::IniFormat,&window);
    home_action=[&window]{for(auto* action:window.findChildren<QAction*>())if(action->isCheckable()&&action->text()=="Pause"){action->trigger();break;}};
    auto* timer=new QTimer(&window);QObject::connect(timer,&QTimer::timeout,&window,[&window,previous=false,retry=Clock::time_point{}]()mutable{
        const bool connected=linked;
        if(connected&&!virtual_pad&&Clock::now()>=retry){
            try{AttachController();}catch(const std::exception& e){DetachController();retry=Clock::now()+std::chrono::seconds(2);qWarning("Double Shot controller: %s",e.what());}
        }
        Pump();
        if(previous!=connected){
            if(!connected)DetachController();
            previous=connected;
            RefreshScreens(false);
        }
    });timer->start(5);
    auto* double_shot=menu.addMenu("Double Shot");double_shot->setObjectName("DoubleShotMenu");
    auto* setup=double_shot->addAction("Set up/Pair...");setup->setObjectName("DoubleShotSetup");
    QObject::connect(setup,&QAction::triggered,&window,[settings,&window]{
        const int mode=doubleshot::desktop::ChooseDevice(&window,physical_fill);
        if(mode<0)return;
        if(mode==1 && physical_fill && worker.joinable()){
            if(!doubleshot::desktop::OpenReceiver(true))
                QMessageBox::warning(&window,"Double Shot","GamePad receiver unavailable.");
            return;
        }
        StopHosting(mode==2);
        try{
            const auto device=mode==1?Device::GamePad:mode==0?Device::Handheld:Device::Off;
            Start(*settings,device,mode==1);
            SaveDevice(*settings,device);
            if(device==Device::Handheld)
                QMessageBox::information(&window,"Double Shot",QString("Host IP: %1\nCode: %2").arg(QString::fromStdString(Address()),Code(*settings)));
        }catch(const std::exception& e){StopHosting();QMessageBox::warning(&window,"Double Shot",e.what());}
    });
    QObject::connect(QCoreApplication::instance(),&QCoreApplication::aboutToQuit,&window,[]{
        doubleshot::desktop::UnregisterApplication(2);
        worker.request_stop();if(worker.joinable())worker.join();
        qInfo("Double Shot stats: input=%llu video=%llu audio=%llu",static_cast<unsigned long long>(received_inputs.load()),static_cast<unsigned long long>(sent_frames.load()),static_cast<unsigned long long>(sent_audio.load()));
        const auto stats=audio.GetStats();
        qInfo("Double Shot audio queue: source=%llu playback=%llu generated=%llu removed=%llu dropped=%llu retimed=%llu peak=%llu",
            static_cast<unsigned long long>(stats.source),static_cast<unsigned long long>(stats.playback),static_cast<unsigned long long>(stats.generated),
            static_cast<unsigned long long>(stats.removed),static_cast<unsigned long long>(stats.dropped),static_cast<unsigned long long>(stats.retimed),static_cast<unsigned long long>(stats.peak));
        Clear();if(virtual_pad){SDL_JoystickClose(virtual_pad);virtual_pad=nullptr;}owner=nullptr;home_action={};
    });
    QObject::connect(&window,&QObject::destroyed,[]{worker.request_stop();if(worker.joinable())worker.join();Clear();owner=nullptr;home_action={};});
    bool exit_ok=false;const auto exit_ms=qEnvironmentVariableIntValue("DOUBLE_SHOT_TEST_EXIT_MS",&exit_ok);
    if(exit_ok&&exit_ms>=1000&&exit_ms<=180000)QTimer::singleShot(exit_ms,QCoreApplication::instance(),&QCoreApplication::quit);
    const auto device=qEnvironmentVariableIsSet("DOUBLE_SHOT_LOOPBACK_CODE")?
        Device::Handheld:LoadDevice(*settings);
    try{Start(*settings,device);}catch(const std::exception& e){StopHosting();qWarning("Double Shot startup: %s",e.what());}
}
bool VerifyMicrophone(){
    using namespace gamepad::link_mic;
    HostBuffer.Clear();linked=true;
    std::array<int16_t,2050> output{};output.fill(1234);
    if(Microphone(output.data()+1,1536)!=0||!HostBuffer.Requested())return false;
    std::array<uint8_t,Bytes> packet{};
    for(unsigned i=0;i<Samples;++i){const auto word=uint16_t(i%16<8?8192:-8192);packet[2*i]=word;packet[2*i+1]=word>>8;}
    unsigned total=0;
    for(unsigned burst=0;burst<12;++burst){
        HostBuffer.Push(packet);HostBuffer.Push(packet);
        const int n=Microphone(output.data()+1,burst%2?2048:1536);
        if(n<=0||n>=1536||output.front()!=1234||output.back()!=1234)return false;
        for(int i=1;i<=n;++i)if(std::abs(int(output[i]))!=8192)return false;
        total+=n;
        if(Microphone(output.data()+1,1536)!=0)return false;
    }
    if(total!=uint64_t(12*Samples*2)*47743/SampleRate)return false;
    linked=false;if(Microphone(output.data()+1,1536)!=-1)return false;
    Clear();
    qInfo("PASS native DS microphone: game-sized1536/2048 requests, actual partial sample counts, signed nonzero PCM, continuous32000-to47743 phase, no premature silence, bootstrap demand and disconnected local fallback. Synthetic PCM only.");
    return true;
}
bool VerifyMicrophoneWire(const char* report){
    try{
        const auto key=wire::ParseKey("AF4EB1C928D7459810ADB57EE6DCA112");
        wire::Host host("127.0.0.1",key);const auto started=wire::Now();uint64_t due=0,readDue=0;bool announced=false;
        wire::Bytes picture(wire::BottomBytes+1);std::fill(picture.begin()+1,picture.end(),96);
        wire::Bytes sound(wire::PcmBytes+1);
        while(wire::Now()-started<8'000'000){
            host.Poll(true);linked=host.Ready();
            if(linked&&!announced){const uint8_t mode=2,state=1;host.Publish(wire::Type::HostMode,{&mode,1});host.Publish(wire::Type::StreamState,{&state,1});announced=true;}
            const auto now=wire::Now();
            if(linked&&now>=due){host.Publish(wire::Type::BottomScreen,picture);host.Publish(wire::Type::Audio,sound);due=now+33'000;}
            if(linked&&now>=readDue){std::array<int16_t,1536> data{};Microphone(data.data(),data.size());readDue=now+30'000;}
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        const auto stats=microphone.GetStats();const bool passed=host.MicPackets()>100&&host.MicPeak()==8192&&stats.nonzero>1000&&stats.peak==8192;
        QFile file(QString::fromUtf8(report));if(!file.open(QIODevice::WriteOnly))return false;
        file.write(QString("{\n\"Passed\":%1,\n\"NativeMelonDSX\":true,\n\"NetworkPackets\":%2,\n\"NetworkPeak\":%3,\n\"GuestSamples\":%4,\n\"GuestNonzeroSamples\":%5,\n\"GuestPeak\":%6,\n\"SyntheticSignal\":true,\n\"PhysicalMicrophonePassed\":false\n}\n")
                       .arg(passed?"true":"false").arg(host.MicPackets()).arg(host.MicPeak()).arg(stats.output).arg(stats.nonzero).arg(stats.peak).toUtf8());
        Clear();return passed;
    }catch(const std::exception& e){qWarning("Native microphone wire check: %s",e.what());Clear();return false;}
}
bool Verify(){
    if(DeviceFromName({})!=Device::Off || DeviceFromName("off")!=Device::Off ||
       DeviceFromName("gamepad")!=Device::GamePad || DeviceFromName("handheld")!=Device::Handheld)return false;
    QTemporaryDir dir;
    if(!dir.isValid())return false;
    QSettings old(dir.filePath("DoubleShot.ini"),QSettings::IniFormat);
    old.setValue("DoubleShot/Device","gamepad");
    old.setValue("DoubleShot/Key","old fixture");
    old.sync();
    QSettings local(dir.filePath("melonDSX-DoubleShot.ini"),QSettings::IniFormat);
    if(LoadDevice(local)!=Device::Off || local.contains("DoubleShot/Key"))return false;
    local.setValue("DoubleShot/Enabled",true);
    local.setValue("DoubleShot/Key","fixture");
    if(LoadDevice(local)!=Device::Off)return false;
    for(auto d:{Device::GamePad,Device::Handheld,Device::Off}){
        SaveDevice(local,d);
        QSettings reopened(local.fileName(),QSettings::IniFormat);
        if(LoadDevice(reopened)!=d || reopened.value("DoubleShot/Key").toString()!="fixture")return false;
    }
    Start(local,LoadDevice(local));
    if(worker.joinable()||virtual_pad||linked||physical_fill)return false;
    wire::Bytes pending(128,0);pending[116]='D';pending[117]='S';pending[118]=1;
    if(!OutputReady(false,{})||OutputReady(true,pending)||OutputReady(true,{}))return false;
    pending[119]=8;if(!OutputReady(true,pending))return false;
    pending[119]=1;if(OutputReady(true,pending))return false;
    if(SDL_Init(SDL_INIT_GAMECONTROLLER)<0)return false;
    const int fixture=SDL_JoystickAttachVirtual(SDL_JOYSTICK_TYPE_GAMECONTROLLER,6,15,0);
    if(fixture<0)return false;
    const auto fixture_id=SDL_JoystickGetDeviceInstanceID(fixture);
    AttachController();
    linked=true;std::array<int16_t,256> microphone{};if(Microphone(microphone.data(),microphone.size())!=0)return false;
    int index=-1;
    for(int i=0;i<SDL_NumJoysticks();++i)if(SDL_JoystickGetDeviceInstanceID(i)==joystick_id)index=i;
    if(!IsRemoteIndex(index)||IsRemoteIndex(fixture)||IsRemoteIndex(-1))return false;
    auto* controller=SDL_GameControllerOpen(index);
    if(!controller)return false;
    {std::lock_guard lock(mutex);latest_input.resize(128);latest_input[2]=0x82;input_time=Clock::now();
        for(unsigned i=0;i<4;++i){latest_input[6+2*i]=0;latest_input[7+2*i]=8;}
        latest_input[116]='D';latest_input[117]='S';latest_input[118]=1;latest_input[119]=1;
        latest_input[18]=4;
    }
    Pump();SDL_JoystickUpdate();
    if(SDL_JoystickNumAxes(virtual_pad)!=6 ||
       SDL_GameControllerGetAxis(controller,SDL_CONTROLLER_AXIS_TRIGGERLEFT)!=0 ||
       SDL_GameControllerGetAxis(controller,SDL_CONTROLLER_AXIS_TRIGGERRIGHT)!=0)return false;
    if(!SDL_GameControllerGetButton(controller,SDL_CONTROLLER_BUTTON_DPAD_UP)||
        SDL_GameControllerGetButton(controller,SDL_CONTROLLER_BUTTON_DPAD_DOWN)||
        !SDL_GameControllerGetButton(controller,SDL_CONTROLLER_BUTTON_B)||
        std::abs(Motion(2)-SDL_STANDARD_GRAVITY)>0.01f)return false;
    {
        std::lock_guard lock(mutex);latest_input[3]=0x80;
    }
    Pump();SDL_JoystickUpdate();
    if(SDL_JoystickGetAxis(virtual_pad,4)!=32767 || SDL_JoystickGetAxis(virtual_pad,5)!=-32768 ||
       SDL_GameControllerGetAxis(controller,SDL_CONTROLLER_AXIS_TRIGGERLEFT)<32000 ||
       SDL_GameControllerGetButton(controller,SDL_CONTROLLER_BUTTON_LEFTSHOULDER))return false;
    {
        std::lock_guard lock(mutex);latest_input[3]=0x40;
    }
    Pump();SDL_JoystickUpdate();
    if(SDL_JoystickGetAxis(virtual_pad,4)!=-32768 || SDL_JoystickGetAxis(virtual_pad,5)!=32767 ||
       SDL_GameControllerGetAxis(controller,SDL_CONTROLLER_AXIS_TRIGGERRIGHT)<32000 ||
       SDL_GameControllerGetButton(controller,SDL_CONTROLLER_BUTTON_RIGHTSHOULDER))return false;
    {
        std::lock_guard lock(mutex);latest_input[3]=0xf0;
    }
    Pump();SDL_JoystickUpdate();
    if(SDL_GameControllerGetAxis(controller,SDL_CONTROLLER_AXIS_TRIGGERLEFT)<32000 ||
       SDL_GameControllerGetAxis(controller,SDL_CONTROLLER_AXIS_TRIGGERRIGHT)<32000 ||
       !SDL_GameControllerGetButton(controller,SDL_CONTROLLER_BUTTON_LEFTSHOULDER) ||
       !SDL_GameControllerGetButton(controller,SDL_CONTROLLER_BUTTON_RIGHTSHOULDER))return false;
    qInfo("PASS: independent LT/RT hotkey axes, raw trigger rest/press, SDL trigger mapping and unchanged L/R shoulders");
    if(SDL_GameControllerRumble(controller,30000,30000,80)<0||rumble_until<=wire::Now())return false;
    SDL_Delay(100);SDL_JoystickUpdate();if(rumble_until)return false;
    {
        std::lock_guard lock(mutex);
        latest_input[6]=0;latest_input[7]=14; // Full right; the D-pad remains independent.
        latest_input[15]=0;latest_input[16]=4;
        latest_input[21]=0;latest_input[22]=8;latest_input[23]=0;
    }
    Pump();SDL_JoystickUpdate();
    if(SDL_GameControllerGetAxis(controller,SDL_CONTROLLER_AXIS_LEFTX)<32000||
       std::abs(Motion(0)+SDL_STANDARD_GRAVITY)>0.01f||std::abs(Motion(3)-0.5f)>0.01f)return false;
    {
        std::lock_guard lock(mutex);input_time=Clock::now()-std::chrono::milliseconds(200);
    }
    Pump();SDL_JoystickUpdate();
    if(SDL_GameControllerGetAxis(controller,SDL_CONTROLLER_AXIS_LEFTX)||
       SDL_GameControllerGetButton(controller,SDL_CONTROLLER_BUTTON_DPAD_UP)||
       SDL_JoystickGetAxis(virtual_pad,4)!=-32768 || SDL_JoystickGetAxis(virtual_pad,5)!=-32768 ||
       std::abs(Motion(2)-SDL_STANDARD_GRAVITY)>0.01f)return false;
    std::array<uint32_t,256*192> chart{};
    constexpr std::array<uint32_t,4> colors{0xff0000,0x00ff00,0x0000ff,0xffffff};
    for(int y=0;y<192;++y)for(int x=0;x<256;++x)chart[y*256+x]=colors[(y>=96)*2+(x>=128)];
    constexpr std::array<std::array<int,4>,4> corners{{{0,1,2,3},{2,0,3,1},{3,2,1,0},{1,3,0,2}}};
    for(int rotation=0;rotation<4;++rotation){
        SetScreenRotation(rotation);video_due={};Video(chart.data(),256,192,256);
        std::shared_ptr<std::array<uint32_t,320*240>> frame;
        {std::lock_guard lock(mutex);frame=picture;}
        if(!frame)return false;
        const BottomScreenLayout layout(rotation);
        ScreenLayout desktop;
        desktop.Setup(320,240,screenLayout_Natural,static_cast<ScreenRotation>(rotation),screenSizing_BotOnly,0,false,false,1,1);
        for(int corner=0;corner<4;++corner){
            const int x=(corner&1)?240:80,y=(corner&2)?230:10;
            if((*frame)[y*320+x]!=colors[corners[rotation][corner]])return false;
            const unsigned rawX=92+(x*3883+160)/320,rawY=3841-(y*3440+120)/240;
            const auto touch=layout.Touch(rawX,rawY);
            int dx=x,dy=y;
            if(!touch || !desktop.GetTouchCoords(dx,dy,false) ||
               std::abs((*touch)[0]-dx)>1 || std::abs((*touch)[1]-dy)>1 ||
               chart[(*touch)[1]*256+(*touch)[0]]!=colors[corners[rotation][corner]])return false;
        }
        if((rotation&1) && ((*frame)[120*320]!=0 || layout.Touch(92,2121)))return false;
        const auto path=qEnvironmentVariable("DOUBLE_SHOT_ROTATION_CAPTURE");
        if(!path.isEmpty()){
            QImage image(reinterpret_cast<const uchar*>(frame->data()),320,240,320*4,QImage::Format_RGB32);
            if(!image.save(path+QString("-%1.png").arg(rotation*90)))return false;
        }
    }
    physical_fill=true;
    for(int rotation=0;rotation<4;++rotation){
        SetScreenRotation(rotation);video_due={};Video(chart.data(),256,192,256);
        std::shared_ptr<std::array<uint32_t,320*240>> frame;
        {std::lock_guard lock(mutex);frame=picture;}
        if(!frame)return false;
        const BottomScreenLayout layout(rotation,true);
        for(int corner=0;corner<4;++corner){
            const int x=(corner&1)?319:0,y=(corner&2)?239:0;
            if((*frame)[y*320+x]!=colors[corners[rotation][corner]])return false;
            const auto touch=layout.Touch(92+(x*3883+160)/320,3841-(y*3440+120)/240);
            if(!touch||chart[(*touch)[1]*256+(*touch)[0]]!=colors[corners[rotation][corner]])return false;
        }
    }
    physical_fill=false;SetScreenRotation(0);
    qInfo("PASS: physical GamePad complete rotated DS bottom image fills all four corners, with matching inverse touch at0/90/180/270; Handheld portrait bars retained");
    qInfo("PASS: actual bottom-video path at 0/90/180/270, desktop transform parity, rotated touch and portrait bar rejection");
    gamepad::link_camera::Frame frame{};std::fill(frame.begin(),frame.begin()+320*240,80);std::fill(frame.begin()+320*240,frame.end(),128);
    for(unsigned i=0;i<gamepad::link_camera::Chunks;++i){wire::Bytes p(gamepad::link_camera::Payload(i)+1);p[0]=i;std::copy_n(frame.data()+i*8192,p.size()-1,p.data()+1);if(!gamepad::link_camera::HostInbox.Push(p,wire::Now()))return false;}
    std::array<uint32_t,256*192/2+2> output{};output.front()=output.back()=0x12345678;
    if(!Camera(output.data()+1,256,192,true,false)||output.front()!=0x12345678||output.back()!=0x12345678)return false;
    Clear();Pump();SDL_JoystickUpdate();
    if(SDL_GameControllerGetButton(controller,SDL_CONTROLLER_BUTTON_B))return false;
    SDL_GameControllerClose(controller);
    StopHosting(true);
    if(virtual_pad||joystick_id!=-1||linked||physical_fill||IsRemoteIndex(index)||
       LocalSlot(fixture_id,index)!=fixture||LocalSlot(-1,fixture)!=fixture||
       LocalSlot(-1,SDL_NumJoysticks()+2)!=0)return false;
    if(SDL_JoystickDetachVirtual(fixture)!=0)return false;
    SDL_Quit();
    qInfo("PASS: native SDL Double Shot controller, D-pad default, face buttons, sticks, signed motion, stale input neutralization, rumble callback, mic and camera bounds, disconnect release");
    return true;
}
}
