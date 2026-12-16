#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <commctrl.h>
#include <shellapi.h>
#include <shlobj.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <mmsystem.h>
#include <wrl/client.h>
#include <atomic>
#include <chrono>
#include <thread>
#include <mutex>
#include <vector>
#include <string>
#include <algorithm>
#include <filesystem>
#include <memory>
#include <stdexcept>
#include <sstream>
#include <iomanip>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <cwchar>
#include <initializer_list>
#include <cstdlib>
using Microsoft::WRL::ComPtr;
using namespace std::chrono;
namespace fs=std::filesystem;
static void check(HRESULT h,const char* context){if(FAILED(h)){std::ostringstream s;s<<context<<" (0x"<<std::hex<<(unsigned long)h<<")";throw std::runtime_error(s.str());}}
static std::wstring wide(const std::string& s){return std::wstring(s.begin(),s.end());}
static constexpr UINT WM_FINISH=WM_APP+1, WM_STATUS=WM_APP+2;
static HWND win=nullptr, statusBar=nullptr;
static std::atomic<bool> stopFlag{false}, pauseFlag{false}, working{false};
static std::atomic<int> frameCount{0};
static std::thread worker;
static std::wstring lastFile;
static void report(const std::wstring& s){PostMessageW(win,WM_STATUS,0,(LPARAM)new std::wstring(s));}
struct MFSession{
 HRESULT com; bool mf=false;
 MFSession():com(CoInitializeEx(nullptr,COINIT_MULTITHREADED)){if(FAILED(com))check(com,"COM"); HRESULT hr=MFStartup(MF_VERSION);if(FAILED(hr)){CoUninitialize();check(hr,"Media Foundation");}mf=true;}
 ~MFSession(){if(mf)MFShutdown();if(SUCCEEDED(com))CoUninitialize();}
};
class Mp4 {
 ComPtr<IMFSinkWriter> writer; DWORD video=0,audio=0; bool hasAudio=false, begun=false;
 int w,h,fps; LONGLONG audioFrames=0;
public:
 Mp4(const std::wstring& path,int width,int height,int rate,int bitrate,bool mic):hasAudio(mic),w(width),h(height),fps(rate){
   ComPtr<IMFAttributes> opts; check(MFCreateAttributes(&opts,2),"Writer attributes");
   opts->SetUINT32(MF_READWRITE_ENABLE_HARDWARE_TRANSFORMS,TRUE);
   check(MFCreateSinkWriterFromURL(path.c_str(),nullptr,opts.Get(),&writer),"Create MP4");
   ComPtr<IMFMediaType> out,in;
   check(MFCreateMediaType(&out),"Video output type");
   out->SetGUID(MF_MT_MAJOR_TYPE,MFMediaType_Video);out->SetGUID(MF_MT_SUBTYPE,MFVideoFormat_H264);
   out->SetUINT32(MF_MT_AVG_BITRATE,bitrate);out->SetUINT32(MF_MT_INTERLACE_MODE,MFVideoInterlace_Progressive);
   MFSetAttributeSize(out.Get(),MF_MT_FRAME_SIZE,w,h);MFSetAttributeRatio(out.Get(),MF_MT_FRAME_RATE,fps,1);MFSetAttributeRatio(out.Get(),MF_MT_PIXEL_ASPECT_RATIO,1,1);
   check(writer->AddStream(out.Get(),&video),"H.264 encoder");
   check(MFCreateMediaType(&in),"Video input type");in->SetGUID(MF_MT_MAJOR_TYPE,MFMediaType_Video);in->SetGUID(MF_MT_SUBTYPE,MFVideoFormat_RGB32);
   in->SetUINT32(MF_MT_INTERLACE_MODE,MFVideoInterlace_Progressive);in->SetUINT32(MF_MT_DEFAULT_STRIDE,w*4);
   MFSetAttributeSize(in.Get(),MF_MT_FRAME_SIZE,w,h);MFSetAttributeRatio(in.Get(),MF_MT_FRAME_RATE,fps,1);MFSetAttributeRatio(in.Get(),MF_MT_PIXEL_ASPECT_RATIO,1,1);
   check(writer->SetInputMediaType(video,in.Get(),nullptr),"RGB video input");
   if(mic){
     out.Reset();in.Reset();check(MFCreateMediaType(&out),"AAC type");
     out->SetGUID(MF_MT_MAJOR_TYPE,MFMediaType_Audio);out->SetGUID(MF_MT_SUBTYPE,MFAudioFormat_AAC);
     out->SetUINT32(MF_MT_AUDIO_NUM_CHANNELS,1);out->SetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND,44100);out->SetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE,16);out->SetUINT32(MF_MT_AUDIO_AVG_BYTES_PER_SECOND,12000);out->SetUINT32(MF_MT_AAC_PAYLOAD_TYPE,0);
     check(writer->AddStream(out.Get(),&audio),"AAC encoder");check(MFCreateMediaType(&in),"PCM type");
     in->SetGUID(MF_MT_MAJOR_TYPE,MFMediaType_Audio);in->SetGUID(MF_MT_SUBTYPE,MFAudioFormat_PCM);
     in->SetUINT32(MF_MT_AUDIO_NUM_CHANNELS,1);in->SetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND,44100);in->SetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE,16);in->SetUINT32(MF_MT_AUDIO_BLOCK_ALIGNMENT,2);in->SetUINT32(MF_MT_AUDIO_AVG_BYTES_PER_SECOND,88200);
     check(writer->SetInputMediaType(audio,in.Get(),nullptr),"PCM audio input");
   }
   check(writer->BeginWriting(),"Begin encoding");begun=true;
 }
 void sample(DWORD stream,const void* bytes,DWORD len,LONGLONG t,LONGLONG d){
   ComPtr<IMFMediaBuffer> b;ComPtr<IMFSample> s; BYTE* p=nullptr;
   check(MFCreateMemoryBuffer(len,&b),"Buffer");check(b->Lock(&p,nullptr,nullptr),"Lock buffer");memcpy(p,bytes,len);b->Unlock();b->SetCurrentLength(len);
   check(MFCreateSample(&s),"Sample");s->AddBuffer(b.Get());s->SetSampleTime(t);s->SetSampleDuration(d);check(writer->WriteSample(stream,s.Get()),"Write recording");
 }
 void frame(const void* p,LONGLONG t){sample(video,p,w*h*4,t,10000000LL/fps);}
 void pcm(const void* p,DWORD n){if(!hasAudio||n<2)return;n&=~1u; LONGLONG next=audioFrames+n/2;
   sample(audio,p,n,audioFrames*10000000/44100,(next*10000000/44100)-(audioFrames*10000000/44100));audioFrames=next;}
 void finish(){if(begun){begun=false;check(writer->Finalize(),"Finalize MP4");}}
 ~Mp4(){if(begun)writer->Finalize();}
};
struct Microphone{
 HWAVEIN handle=nullptr; struct Slot{WAVEHDR hdr{};std::vector<char> data;bool prepared=false;}; Slot slots[6];bool running=false;
 void open(){
  WAVEFORMATEX f{};f.wFormatTag=WAVE_FORMAT_PCM;f.nChannels=1;f.nSamplesPerSec=44100;f.wBitsPerSample=16;f.nBlockAlign=2;f.nAvgBytesPerSec=88200;
  if(waveInOpen(&handle,WAVE_MAPPER,&f,0,0,CALLBACK_NULL)!=MMSYSERR_NOERROR)throw std::runtime_error("Cannot open default microphone. Check Windows microphone permissions.");
  for(auto& s:slots){s.data.resize(8820);s.hdr.lpData=s.data.data();s.hdr.dwBufferLength=(DWORD)s.data.size();if(waveInPrepareHeader(handle,&s.hdr,sizeof(WAVEHDR))!=MMSYSERR_NOERROR)throw std::runtime_error("Prepare microphone");s.prepared=true;}
 }
 void start(){if(!handle||running)return;for(auto& s:slots){s.hdr.dwBytesRecorded=0;if(waveInAddBuffer(handle,&s.hdr,sizeof(WAVEHDR))!=MMSYSERR_NOERROR)throw std::runtime_error("Queue microphone");}
  if(waveInStart(handle)!=MMSYSERR_NOERROR)throw std::runtime_error("Start microphone");running=true;}
 void drain(Mp4& writer,bool requeue){if(!handle)return;for(auto& s:slots){if(s.prepared&&(s.hdr.dwFlags&WHDR_DONE)){if(s.hdr.dwBytesRecorded)writer.pcm(s.data.data(),s.hdr.dwBytesRecorded);s.hdr.dwBytesRecorded=0;
   if(requeue&&waveInAddBuffer(handle,&s.hdr,sizeof(WAVEHDR))!=MMSYSERR_NOERROR)throw std::runtime_error("Microphone queue");}}}
 void pause(Mp4& w){if(running){waveInReset(handle);running=false;drain(w,false);}}
 ~Microphone(){if(handle){waveInReset(handle);for(auto& s:slots)if(s.prepared)waveInUnprepareHeader(handle,&s.hdr,sizeof(WAVEHDR));waveInClose(handle);}}
};
struct Surface{
 HDC screen=nullptr, dc=nullptr; HBITMAP bmp=nullptr, old=nullptr; void* bits=nullptr; int w,h;
 Surface(int width,int height):w(width),h(height){screen=GetDC(nullptr);dc=CreateCompatibleDC(screen);BITMAPINFO info{};info.bmiHeader.biSize=sizeof(BITMAPINFOHEADER);info.bmiHeader.biWidth=w;info.bmiHeader.biHeight=h;info.bmiHeader.biPlanes=1;info.bmiHeader.biBitCount=32;info.bmiHeader.biCompression=BI_RGB;
  bmp=CreateDIBSection(screen,&info,DIB_RGB_COLORS,&bits,nullptr,0);if(!screen||!dc||!bmp||!bits){cleanup();throw std::runtime_error("Cannot allocate screen buffer");}old=(HBITMAP)SelectObject(dc,bmp);SetStretchBltMode(dc,COLORONCOLOR);}
 void cleanup(){if(dc&&old)SelectObject(dc,old);if(bmp)DeleteObject(bmp);if(dc)DeleteDC(dc);if(screen)ReleaseDC(nullptr,screen);}
 ~Surface(){cleanup();}
};
struct Camera{
 std::atomic<bool> quit{false},ready{false},failed{false};std::thread t;std::mutex mx,srcMx;ComPtr<IMFMediaSource> source;
 std::vector<BYTE> pixels;LONG w=0,h=0,stride=0;
 void start(){t=std::thread([this]{
 try{MFSession mf;ComPtr<IMFAttributes> a;check(MFCreateAttributes(&a,1),"Camera attributes");a->SetGUID(MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE,MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE_VIDCAP_GUID);
  IMFActivate** devices=nullptr;UINT32 count=0;check(MFEnumDeviceSources(a.Get(),&devices,&count),"List cameras");
  ComPtr<IMFMediaSource> local;HRESULT act=count?devices[0]->ActivateObject(IID_PPV_ARGS(&local)):E_FAIL;for(UINT32 i=0;i<count;i++)devices[i]->Release();CoTaskMemFree(devices);check(act,"No camera or permission denied");
  {std::lock_guard<std::mutex> l(srcMx);source=local;} if(quit){local->Shutdown();return;}
  a.Reset();MFCreateAttributes(&a,2);a->SetUINT32(MF_SOURCE_READER_ENABLE_VIDEO_PROCESSING,TRUE);
  ComPtr<IMFSourceReader> r;check(MFCreateSourceReaderFromMediaSource(local.Get(),a.Get(),&r),"Open camera");
  // Prefer a small native resolution to minimize memory and CPU use.
  DWORD best=0;UINT32 bestScore=~0u;for(DWORD i=0;;i++){ComPtr<IMFMediaType> mt;if(FAILED(r->GetNativeMediaType(MF_SOURCE_READER_FIRST_VIDEO_STREAM,i,&mt)))break;UINT32 x=0,y=0;MFGetAttributeSize(mt.Get(),MF_MT_FRAME_SIZE,&x,&y);if(!x||!y)continue;UINT32 score=(UINT32)(std::abs((int)x-640)+std::abs((int)y-480));if(score<bestScore){best=i;bestScore=score;}}
  ComPtr<IMFMediaType> native;UINT32 cw=640,ch=480;if(SUCCEEDED(r->GetNativeMediaType(MF_SOURCE_READER_FIRST_VIDEO_STREAM,best,&native))){MFGetAttributeSize(native.Get(),MF_MT_FRAME_SIZE,&cw,&ch);r->SetCurrentMediaType(MF_SOURCE_READER_FIRST_VIDEO_STREAM,nullptr,native.Get());}
  ComPtr<IMFMediaType> mt;MFCreateMediaType(&mt);mt->SetGUID(MF_MT_MAJOR_TYPE,MFMediaType_Video);mt->SetGUID(MF_MT_SUBTYPE,MFVideoFormat_RGB32);MFSetAttributeSize(mt.Get(),MF_MT_FRAME_SIZE,cw,ch);
  check(r->SetCurrentMediaType(MF_SOURCE_READER_FIRST_VIDEO_STREAM,nullptr,mt.Get()),"Camera RGB conversion");
  mt.Reset();check(r->GetCurrentMediaType(MF_SOURCE_READER_FIRST_VIDEO_STREAM,&mt),"Camera format");MFGetAttributeSize(mt.Get(),MF_MT_FRAME_SIZE,&cw,&ch);UINT32 st=0;if(FAILED(mt->GetUINT32(MF_MT_DEFAULT_STRIDE,&st)))st=cw*4;LONG pitch=(LONG)st;
  if(cw==0||ch==0||cw>3840||ch>2160||std::abs(pitch)<(LONG)(cw*4))throw std::runtime_error("Unsupported camera size");
  while(!quit){DWORD flags=0;ComPtr<IMFSample> sample;HRESULT hr=r->ReadSample(MF_SOURCE_READER_FIRST_VIDEO_STREAM,0,nullptr,&flags,nullptr,&sample);if(FAILED(hr)||flags&MF_SOURCE_READERF_ENDOFSTREAM)break;if(!sample)continue;
   ComPtr<IMFMediaBuffer> b;if(FAILED(sample->ConvertToContiguousBuffer(&b)))continue;BYTE* p=nullptr;DWORD len=0;if(FAILED(b->Lock(&p,nullptr,&len)))continue;
   if(len>=(DWORD)(std::abs(pitch)*ch)){std::lock_guard<std::mutex> l(mx);w=(LONG)cw;h=(LONG)ch;stride=pitch;pixels.resize((size_t)cw*ch*4);for(UINT32 y=0;y<ch;y++)memcpy(pixels.data()+(size_t)y*cw*4,p+(size_t)(pitch<0?ch-1-y:y)*std::abs(pitch),cw*4);ready=true;}
   b->Unlock();
  }
  local->Shutdown();if(!quit)failed=true;
 }catch(...){failed=true;}
 });}
 void draw(HDC dc,int x,int y,int size,bool round){std::lock_guard<std::mutex> l(mx);if(pixels.empty())return;int saved=SaveDC(dc);if(round){HRGN clip=CreateEllipticRgn(x,y,x+size,y+size);SelectClipRgn(dc,clip);DeleteObject(clip);}BITMAPINFO bi{};bi.bmiHeader.biSize=sizeof(BITMAPINFOHEADER);bi.bmiHeader.biWidth=w;bi.bmiHeader.biHeight=h;bi.bmiHeader.biPlanes=1;bi.bmiHeader.biBitCount=32;bi.bmiHeader.biCompression=BI_RGB;
  int crop=std::min(w,h);StretchDIBits(dc,x,y,size,size,(w-crop)/2,(h-crop)/2,crop,crop,pixels.data(),&bi,DIB_RGB_COLORS,SRCCOPY);RestoreDC(dc,saved);if(round){auto pen=CreatePen(PS_SOLID,3,RGB(255,255,255));auto oldPen=SelectObject(dc,pen);auto oldBrush=SelectObject(dc,GetStockObject(NULL_BRUSH));Ellipse(dc,x,y,x+size,y+size);SelectObject(dc,oldBrush);SelectObject(dc,oldPen);DeleteObject(pen);}}
 void stop(){quit=true;{std::lock_guard<std::mutex> l(srcMx);if(source)source->Shutdown();}if(t.joinable())t.join();{std::lock_guard<std::mutex> l(srcMx);source.Reset();}}
 ~Camera(){stop();}
};
struct Config{RECT area{};int height=480,fps=15,bitrate=1300000,countdown=3,cameraSize=22,camPosition=0;bool mic=false,camera=false,round=true,cursor=true,ripple=true,zoom=false,clickSound=false;std::wstring path;};
static void drawHighlight(HDC dc,int x,int y,int radius,COLORREF color){HPEN pen=CreatePen(PS_SOLID,3,color);auto old=SelectObject(dc,pen), brush=SelectObject(dc,GetStockObject(NULL_BRUSH));Ellipse(dc,x-radius,y-radius,x+radius,y+radius);SelectObject(dc,brush);SelectObject(dc,old);DeleteObject(pen);}
static void record(Config c){
 std::wstring message;bool success=false;std::wstring temp=c.path+L".partial.mp4";
 try{
  MFSession mf;
  for(int i=c.countdown;i>0&&!stopFlag;i--){report(L"Recording starts in "+std::to_wstring(i)+L" seconds. F9 to stop.");for(int j=0;j<10&&!stopFlag;j++)Sleep(100);}
  if(stopFlag)throw std::runtime_error("Cancelled before recording");
  int sw=c.area.right-c.area.left,sh=c.area.bottom-c.area.top;
  if(sw<=0||sh<=0)throw std::runtime_error("Invalid capture region");
  int h=std::min(c.height,sh)&~1, w=(int)((double)sw*h/sh)&~1;if(w>1920){w=1920;h=(int)((double)sh*w/sw)&~1;}if(w<16||h<16)throw std::runtime_error("Capture area too smallFont");
  Surface surface(w,h);Camera camera;if(c.camera){camera.start();for(int i=0;i<50&&!camera.ready&&!camera.failed&&!stopFlag;i++)Sleep(100);if(!camera.ready)throw std::runtime_error("Camera unavailable. Check camera permission or switch overlay off.");}
  Mp4 writer(temp,w,h,c.fps,c.bitrate,c.mic);Microphone mic;if(c.mic){mic.open();mic.start();}
  report(L"Recording - F8 pause / F9 stop");
  auto start=steady_clock::now(),next=start, clickTime=start-seconds(10);auto paused=steady_clock::duration::zero();bool oldDown=false;
  const auto interval=nanoseconds(1000000000LL/c.fps); LONGLONG last=-1;
  while(!stopFlag){
   if(pauseFlag){auto p=steady_clock::now();mic.pause(writer);while(pauseFlag&&!stopFlag)Sleep(40);paused+=steady_clock::now()-p;next=steady_clock::now();if(!stopFlag&&c.mic)mic.start();continue;}
   auto now=steady_clock::now();if(now<next){mic.drain(writer,true);Sleep(2);continue;}next=std::max(next+interval,now+interval/4);
   POINT mouse{};GetCursorPos(&mouse);bool pressed=(GetAsyncKeyState(VK_LBUTTON)&0x8000)!=0||(GetAsyncKeyState(VK_RBUTTON)&0x8000)!=0;bool click=pressed&&!oldDown;oldDown=pressed;if(click){clickTime=now;if(c.clickSound)MessageBeep(MB_OK);}
   double elapsed=duration<double>(now-clickTime).count();double z=c.zoom&&elapsed<1.4?1+0.32*std::min(1.0,std::min(elapsed*9,(1.4-elapsed)*5)):1.0;
   int vw=(int)(sw/z),vh=(int)(sh/z);int sx=std::clamp(mouse.x-vw/2,c.area.left,c.area.right-vw),sy=std::clamp(mouse.y-vh/2,c.area.top,c.area.bottom-vh);
   if(!StretchBlt(surface.dc,0,0,w,h,surface.screen,sx,sy,vw,vh,SRCCOPY|CAPTUREBLT))throw std::runtime_error("Screen capture failed (secure desktop or display disconnected)");
   int mx=(mouse.x-sx)*w/vw,my=(mouse.y-sy)*h/vh;
   if(c.cursor){CURSORINFO ci{};ci.cbSize=sizeof(ci);if(GetCursorInfo(&ci)&&(ci.flags&CURSOR_SHOWING)){ICONINFO ii{};if(GetIconInfo(ci.hCursor,&ii)){DrawIconEx(surface.dc,mx-(int)ii.xHotspot,my-(int)ii.yHotspot,ci.hCursor,0,0,0,nullptr,DI_NORMAL);if(ii.hbmMask)DeleteObject(ii.hbmMask);if(ii.hbmColor)DeleteObject(ii.hbmColor);}}}
   if(c.ripple&&elapsed<0.55)drawHighlight(surface.dc,mx,my,12+(int)(elapsed*43),RGB(255,204,50));
   if(c.camera){int size=std::max(64,h*c.cameraSize/100);int x=c.camPosition%2==0?w-size-14:14;int y=c.camPosition<2?h-size-14:14;camera.draw(surface.dc,x,y,size,c.round);}
   GdiFlush();LONGLONG ts=duration_cast<nanoseconds>(now-start-paused).count()/100;ts=std::max(ts,last+1);writer.frame(surface.bits,ts);last=ts;frameCount++;mic.drain(writer,true);
  }
  mic.pause(writer); if(frameCount.load()==0)throw std::runtime_error("No frames captured");writer.finish();camera.stop();
  if(!MoveFileExW(temp.c_str(),c.path.c_str(),MOVEFILE_WRITE_THROUGH))throw std::runtime_error("Could not rename recording. Your temporary MP4 may be recoverable.");
  success=true;message=L"Saved: "+c.path;
 }catch(const std::exception& e){message=L"Recording stopped: "+wide(e.what());}
 if(success)lastFile=c.path;
 PostMessageW(win,WM_FINISH,success,(LPARAM)new std::wstring(message));
}
enum {ID_MODE=100,ID_PROFILE,ID_MIC,ID_CAMERA,ID_ROUND,ID_CURSOR,ID_RIPPLE,ID_ZOOM,ID_SOUND,ID_COUNT,ID_POSITION,ID_SIZE,ID_X,ID_Y,ID_W,ID_H,ID_WINDOW,ID_MINIMIZE,ID_START,ID_PAUSE,ID_STOP,ID_OPEN,ID_FOLDER,ID_BROWSE,ID_DEST,ID_REFRESH,ID_TIMER=301};
static HFONT regular=nullptr,big=nullptr,smallFont=nullptr;static HBRUSH bg=nullptr,brand=nullptr;static std::vector<HWND> mutableControls;static std::vector<HWND> windowList;static HWND timerLabel=nullptr,infoLabel=nullptr;
static HWND control(int id){return GetDlgItem(win,id);}
static std::wstring getText(HWND h){int n=GetWindowTextLengthW(h);std::wstring s(n+1,L'\0');GetWindowTextW(h,s.data(),n+1);s.resize(n);return s;}
static void put(int id,const std::wstring& s){SetWindowTextW(control(id),s.c_str());}
static int selection(int id){return (int)SendMessageW(control(id),CB_GETCURSEL,0,0);}
static bool checked(int id){return SendMessageW(control(id),BM_GETCHECK,0,0)==BST_CHECKED;}
static int number(int id,int lo,int hi){auto s=getText(control(id));size_t n=0;int v=std::stoi(s,&n);if(n!=s.size()||v<lo||v>hi)throw std::runtime_error("Region value out of range");return v;}
static HWND add(const wchar_t* klass,const wchar_t* text,DWORD style,int x,int y,int w,int h,int id=0,bool mutableItem=false){
 HWND hnd=CreateWindowExW((wcscmp(klass,L"EDIT")==0?WS_EX_CLIENTEDGE:0),klass,text,WS_CHILD|WS_VISIBLE|style,x,y,w,h,win,(HMENU)(INT_PTR)id,GetModuleHandleW(nullptr),nullptr);
 SendMessageW(hnd,WM_SETFONT,(WPARAM)regular,TRUE);if(mutableItem)mutableControls.push_back(hnd);return hnd;
}
static void label(const wchar_t* s,int x,int y,int w=180,int h=21){add(L"STATIC",s,0,x,y,w,h);}
static void combo(int id,int x,int y,int w,std::initializer_list<const wchar_t*> items,int sel=0){
 HWND h=add(WC_COMBOBOXW,L"",CBS_DROPDOWNLIST|WS_TABSTOP|WS_VSCROLL,x,y,w,180,id,true);for(auto s:items)SendMessageW(h,CB_ADDSTRING,0,(LPARAM)s);SendMessageW(h,CB_SETCURSEL,sel,0);}
static void checkBox(int id,const wchar_t* s,int x,int y,int w,bool on){HWND h=add(L"BUTTON",s,BS_AUTOCHECKBOX|WS_TABSTOP,x,y,w,25,id,true);SendMessageW(h,BM_SETCHECK,on?BST_CHECKED:BST_UNCHECKED,0);}
static void button(int id,const wchar_t* s,int x,int y,int w,int h=34,bool mut=false){add(L"BUTTON",s,BS_PUSHBUTTON|WS_TABSTOP,x,y,w,h,id,mut);}
static void edit(int id,const wchar_t* s,int x,int y,int w){add(L"EDIT",s,WS_TABSTOP|ES_AUTOHSCROLL,x,y,w,27,id,true);}
static BOOL CALLBACK enumWindow(HWND h,LPARAM){if(h==win||!IsWindowVisible(h)||GetWindow(h,GW_OWNER)||!GetWindowTextLengthW(h))return TRUE;std::wstring s=getText(h);if(s.empty())return TRUE;windowList.push_back(h);SendMessageW(control(ID_WINDOW),CB_ADDSTRING,0,(LPARAM)s.c_str());return TRUE;}
static void refreshWindows(){windowList.clear();SendMessageW(control(ID_WINDOW),CB_RESETCONTENT,0,0);EnumWindows(enumWindow,0);if(!windowList.empty())SendMessageW(control(ID_WINDOW),CB_SETCURSEL,0,0);}
static void modeChanged(){int mode=selection(ID_MODE);for(int id:{ID_X,ID_Y,ID_W,ID_H})EnableWindow(control(id),!working&&mode==2);EnableWindow(control(ID_WINDOW),!working&&mode==3);EnableWindow(control(ID_REFRESH),!working&&mode==3);}
static std::wstring defaultFolder(){PWSTR p=nullptr;std::wstring path;if(SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Videos,0,nullptr,&p))){path=p;CoTaskMemFree(p);}else{wchar_t buf[MAX_PATH];GetTempPathW(MAX_PATH,buf);path=buf;}return (fs::path(path)/L"NovaScreen").wstring();}
static void browseFolder(){IFileDialog* d=nullptr;if(FAILED(CoCreateInstance(CLSID_FileOpenDialog,nullptr,CLSCTX_INPROC_SERVER,IID_PPV_ARGS(&d))))return;DWORD f=0;d->GetOptions(&f);d->SetOptions(f|FOS_PICKFOLDERS|FOS_FORCEFILESYSTEM);if(SUCCEEDED(d->Show(win))){IShellItem* item=nullptr;if(SUCCEEDED(d->GetResult(&item))){PWSTR p=nullptr;if(SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH,&p))){put(ID_DEST,p);CoTaskMemFree(p);}item->Release();}}d->Release();}
static void setRecordingUi(bool active){for(HWND h:mutableControls)EnableWindow(h,!active);EnableWindow(control(ID_START),!active);EnableWindow(control(ID_PAUSE),active);EnableWindow(control(ID_STOP),active);EnableWindow(control(ID_OPEN),!active&&!lastFile.empty());EnableWindow(control(ID_FOLDER),!active);if(!active)modeChanged();}
static Config configFromUi(){
 Config c;int mode=selection(ID_MODE);RECT r{};
 if(mode==0){r={0,0,GetSystemMetrics(SM_CXSCREEN),GetSystemMetrics(SM_CYSCREEN)};}
 else if(mode==1)r={GetSystemMetrics(SM_XVIRTUALSCREEN),GetSystemMetrics(SM_YVIRTUALSCREEN),GetSystemMetrics(SM_XVIRTUALSCREEN)+GetSystemMetrics(SM_CXVIRTUALSCREEN),GetSystemMetrics(SM_YVIRTUALSCREEN)+GetSystemMetrics(SM_CYVIRTUALSCREEN)};
 else if(mode==2){int x=number(ID_X,-32768,32768),y=number(ID_Y,-32768,32768),w=number(ID_W,32,16384),h=number(ID_H,32,16384);r={x,y,x+w,y+h};}
 else {int i=selection(ID_WINDOW);if(i<0||i>=(int)windowList.size()||!IsWindow(windowList[i]))throw std::runtime_error("Select an available window");if(IsIconic(windowList[i]))ShowWindow(windowList[i],SW_RESTORE);GetWindowRect(windowList[i],&r);SetForegroundWindow(windowList[i]);}
 RECT bounds={GetSystemMetrics(SM_XVIRTUALSCREEN),GetSystemMetrics(SM_YVIRTUALSCREEN),GetSystemMetrics(SM_XVIRTUALSCREEN)+GetSystemMetrics(SM_CXVIRTUALSCREEN),GetSystemMetrics(SM_YVIRTUALSCREEN)+GetSystemMetrics(SM_CYVIRTUALSCREEN)};
 if(!IntersectRect(&c.area,&r,&bounds)||c.area.right-c.area.left<32||c.area.bottom-c.area.top<32)throw std::runtime_error("Choose a visible screen region");
 switch(selection(ID_PROFILE)){case 0:c.height=480;c.fps=15;c.bitrate=850000;break;case 1:c.height=720;c.fps=20;c.bitrate=1500000;break;case 2:c.height=720;c.fps=30;c.bitrate=2400000;break;case 3:c.height=1080;c.fps=30;c.bitrate=4500000;break;default:c.height=1080;c.fps=60;c.bitrate=7500000;}
 c.mic=checked(ID_MIC);c.camera=checked(ID_CAMERA);c.round=checked(ID_ROUND);c.cursor=checked(ID_CURSOR);c.ripple=checked(ID_RIPPLE);c.zoom=checked(ID_ZOOM);c.clickSound=checked(ID_SOUND);c.camPosition=std::max(0,selection(ID_POSITION));c.cameraSize=selection(ID_SIZE)==0?16:selection(ID_SIZE)==2?30:22;c.countdown=selection(ID_COUNT)==0?0:selection(ID_COUNT)==2?5:3;
 std::wstring dir=getText(control(ID_DEST));if(dir.empty())throw std::runtime_error("Select a destination");fs::create_directories(dir);auto space=fs::space(dir);if(space.available<128ULL*1024*1024)throw std::runtime_error("Less than 128 MB free in destination");
 SYSTEMTIME now{};GetLocalTime(&now);wchar_t name[100];swprintf_s(name,L"NovaScreen_%04u%02u%02u_%02u%02u%02u_%03u.mp4",now.wYear,now.wMonth,now.wDay,now.wHour,now.wMinute,now.wSecond,now.wMilliseconds);
 c.path=(fs::path(dir)/name).wstring();return c;
}
static void startRecord(){
 if(working)return;
 try{Config c=configFromUi();stopFlag=false;pauseFlag=false;frameCount=0;working=true;setRecordingUi(true);SetWindowTextW(statusBar,L"Starting recording...");SetWindowTextW(control(ID_PAUSE),L"Pause  F8");if(checked(ID_MINIMIZE))ShowWindow(win,SW_MINIMIZE);worker=std::thread(record,c);}
 catch(const std::exception& e){working=false;setRecordingUi(false);MessageBoxW(win,wide(e.what()).c_str(),L"Cannot start recording",MB_OK|MB_ICONERROR);}
}
static void pauseRecord(){if(!working||stopFlag)return;bool p=!pauseFlag.load();pauseFlag=p;SetWindowTextW(control(ID_PAUSE),p?L"Resume  F8":L"Pause  F8");SetWindowTextW(statusBar,p?L"Paused - F8 resume / F9 stop":L"Recording - F8 pause / F9 stop");}
static void stopRecord(){if(working){stopFlag=true;SetWindowTextW(statusBar,L"Finalizing MP4 - please wait...");EnableWindow(control(ID_STOP),FALSE);EnableWindow(control(ID_PAUSE),FALSE);}}
static void makeUi(){
 regular=CreateFontW(-16,0,0,0,FW_NORMAL,FALSE,FALSE,FALSE,DEFAULT_CHARSET,OUT_DEFAULT_PRECIS,CLIP_DEFAULT_PRECIS,CLEARTYPE_QUALITY,DEFAULT_PITCH,L"Segoe UI");
 big=CreateFontW(-31,0,0,0,FW_BOLD,FALSE,FALSE,FALSE,DEFAULT_CHARSET,OUT_DEFAULT_PRECIS,CLIP_DEFAULT_PRECIS,CLEARTYPE_QUALITY,DEFAULT_PITCH,L"Segoe UI");
 smallFont=CreateFontW(-13,0,0,0,FW_NORMAL,FALSE,FALSE,FALSE,DEFAULT_CHARSET,OUT_DEFAULT_PRECIS,CLIP_DEFAULT_PRECIS,CLEARTYPE_QUALITY,DEFAULT_PITCH,L"Segoe UI");
 bg=CreateSolidBrush(RGB(247,249,252));brand=CreateSolidBrush(RGB(19,35,60));
 label(L"CAPTURE",24,96);label(L"RECORDING QUALITY",391,96);
 combo(ID_MODE,24,120,340,{L"Primary screen",L"All monitors",L"Custom region",L"Selected window"});
 combo(ID_PROFILE,391,120,360,{L"Ultra Lite  •  480p / 15 FPS",L"Eco  •  720p / 20 FPS",L"Balanced  •  720p / 30 FPS",L"Full HD  •  1080p / 30 FPS",L"Performance  •  1080p / 60 FPS"});
 label(L"Region  X",24,157,70);edit(ID_X,L"0",94,153,65);label(L"Y",171,157,20);edit(ID_Y,L"0",190,153,65);label(L"W",266,157,22);edit(ID_W,L"1280",286,153,80);label(L"H",377,157,24);edit(ID_H,L"720",400,153,79);
 label(L"Window",24,194,68);combo(ID_WINDOW,94,190,559,{});button(ID_REFRESH,L"Refresh",663,189,88,29,true);
 label(L"VIDEO & AUDIO",24,239);label(L"CURSOR EFFECTS",391,239);
 checkBox(ID_MIC,L"Record default microphone",24,264,340,false);
 checkBox(ID_CAMERA,L"Webcam overlay (first camera)",24,292,340,false);
 checkBox(ID_ROUND,L"Round camera frame",24,320,340,true);
 checkBox(ID_CURSOR,L"Show mouse cursor",391,264,350,true);
 checkBox(ID_RIPPLE,L"Click ripple animation",391,292,350,true);
 checkBox(ID_ZOOM,L"Smooth click zoom",391,320,350,false);
 checkBox(ID_SOUND,L"Play click sound (speaker)",391,348,350,false);
 label(L"Camera position",24,353,125);combo(ID_POSITION,152,349,195,{L"Bottom right",L"Bottom left",L"Top right",L"Top left"});
 label(L"Camera size",24,387,125);combo(ID_SIZE,152,383,195,{L"Small",L"Medium",L"Large"},1);
 label(L"Countdown",391,387,115);combo(ID_COUNT,505,383,246,{L"None",L"3 seconds",L"5 seconds"},1);
 checkBox(ID_MINIMIZE,L"Minimize studio when recording",24,424,350,true);
 label(L"SAVE LOCATION",24,464,180);edit(ID_DEST,defaultFolder().c_str(),24,489,615);button(ID_BROWSE,L"Browse...",650,488,101,29,true);
 button(ID_START,L"Start recording",24,536,195,43);button(ID_PAUSE,L"Pause  F8",230,536,121,43);button(ID_STOP,L"Stop  F9",361,536,121,43);button(ID_OPEN,L"Play last",492,536,120,43);button(ID_FOLDER,L"Folder",622,536,129,43);
 statusBar=add(L"STATIC",L"Ready. Ultra Lite recommended for 2 GB RAM PCs.",0,24,595,727,25);
 timerLabel=add(L"STATIC",L"Frames: 0",0,24,624,270,22);infoLabel=add(L"STATIC",L"Offline • MP4 / H.264 • No AI",SS_RIGHT,360,624,391,22);
 SendMessageW(infoLabel,WM_SETFONT,(WPARAM)smallFont,TRUE);EnableWindow(control(ID_OPEN),FALSE);setRecordingUi(false);refreshWindows();modeChanged();
 if(!RegisterHotKey(win,ID_PAUSE,MOD_NOREPEAT,VK_F8)||!RegisterHotKey(win,ID_STOP,MOD_NOREPEAT,VK_F9))SetWindowTextW(statusBar,L"One or more hotkeys unavailable. Use window controls.");
 SetTimer(win,ID_TIMER,500,nullptr);
}
static LRESULT CALLBACK proc(HWND hwnd,UINT msg,WPARAM wp,LPARAM lp){
 switch(msg){
 case WM_CREATE:win=hwnd;makeUi();return 0;
 case WM_PAINT:{PAINTSTRUCT ps;HDC dc=BeginPaint(hwnd,&ps);RECT a{0,0,785,79};FillRect(dc,&a,brand);SetBkMode(dc,TRANSPARENT);SetTextColor(dc,RGB(255,255,255));SelectObject(dc,big);TextOutW(dc,24,10,L"NovaScreen Studio",(int)wcslen(L"NovaScreen Studio"));SelectObject(dc,regular);SetTextColor(dc,RGB(187,205,227));TextOutW(dc,26,47,L"NOVACRAFT TECHNOLOGY  /  Lightweight Windows Recorder",(int)wcslen(L"NOVACRAFT TECHNOLOGY  /  Lightweight Windows Recorder"));EndPaint(hwnd,&ps);return 0;}
 case WM_CTLCOLORSTATIC:case WM_CTLCOLORBTN:{HDC dc=(HDC)wp;SetTextColor(dc,RGB(34,49,72));SetBkColor(dc,RGB(247,249,252));return (LRESULT)bg;}
 case WM_COMMAND:{int id=LOWORD(wp);if(id==ID_MODE&&HIWORD(wp)==CBN_SELCHANGE)modeChanged();else if(id==ID_REFRESH)refreshWindows();else if(id==ID_BROWSE)browseFolder();else if(id==ID_START)startRecord();else if(id==ID_PAUSE)pauseRecord();else if(id==ID_STOP)stopRecord();else if(id==ID_OPEN&&!lastFile.empty())ShellExecuteW(hwnd,L"open",lastFile.c_str(),nullptr,nullptr,SW_SHOWNORMAL);else if(id==ID_FOLDER){auto p=getText(control(ID_DEST));try{fs::create_directories(p);ShellExecuteW(hwnd,L"open",p.c_str(),nullptr,nullptr,SW_SHOWNORMAL);}catch(...){MessageBoxW(hwnd,L"Cannot open destination",L"NovaScreen",MB_OK);}}return 0;}
 case WM_HOTKEY:if(wp==ID_PAUSE)pauseRecord();if(wp==ID_STOP)stopRecord();return 0;
 case WM_TIMER:if(wp==ID_TIMER){SetWindowTextW(timerLabel,(L"Frames: "+std::to_wstring(frameCount.load())).c_str());}return 0;
 case WM_STATUS:{std::unique_ptr<std::wstring> s((std::wstring*)lp);SetWindowTextW(statusBar,s->c_str());return 0;}
 case WM_FINISH:{std::unique_ptr<std::wstring> s((std::wstring*)lp);if(worker.joinable())worker.join();working=false;pauseFlag=false;setRecordingUi(false);ShowWindow(hwnd,SW_RESTORE);SetForegroundWindow(hwnd);SetWindowTextW(statusBar,s->c_str());if(!wp)MessageBoxW(hwnd,s->c_str(),L"NovaScreen",MB_OK|MB_ICONWARNING);return 0;}
 case WM_CLOSE:if(working){if(MessageBoxW(hwnd,L"Stop recording and save first?",L"NovaScreen",MB_YESNO|MB_ICONQUESTION)==IDYES)stopRecord();return 0;}DestroyWindow(hwnd);return 0;
 case WM_DESTROY:KillTimer(hwnd,ID_TIMER);UnregisterHotKey(hwnd,ID_PAUSE);UnregisterHotKey(hwnd,ID_STOP);if(regular)DeleteObject(regular);if(big)DeleteObject(big);if(smallFont)DeleteObject(smallFont);if(bg)DeleteObject(bg);if(brand)DeleteObject(brand);PostQuitMessage(0);return 0;
 }return DefWindowProcW(hwnd,msg,wp,lp);
}
static int selfTest(){
 try{MFSession mf;wchar_t dir[MAX_PATH]{};GetTempPathW(MAX_PATH,dir);auto p=(fs::path(dir)/L"NovaScreen-encoder-test.mp4").wstring();DeleteFileW(p.c_str());
  {Mp4 mp(p,320,240,15,350000,true);std::vector<BYTE> pic(320*240*4);std::vector<short> pcm(2940);for(int f=0;f<30;f++){for(int y=0;y<240;y++)for(int x=0;x<320;x++){int i=(y*320+x)*4;pic[i]=(BYTE)(x+f);pic[i+1]=(BYTE)y;pic[i+2]=(BYTE)(f*7);pic[i+3]=255;}mp.frame(pic.data(),f*10000000LL/15);mp.pcm(pcm.data(),(DWORD)(pcm.size()*2));}mp.finish();}
  auto size=fs::file_size(p);DeleteFileW(p.c_str());return size>1000?0:2;
 }catch(const std::exception& e){FILE* f=nullptr;fopen_s(&f,"encoder-test-error.txt","w");if(f){fprintf(f,"%s\n",e.what());fclose(f);}return 3;}
}
int WINAPI wWinMain(HINSTANCE instance,HINSTANCE,LPWSTR cmd,int show){
 if(wcsstr(cmd,L"--self-test"))return selfTest();
 SetProcessDPIAware();HRESULT com=CoInitializeEx(nullptr,COINIT_APARTMENTTHREADED);
 INITCOMMONCONTROLSEX ic{sizeof(ic),ICC_STANDARD_CLASSES};InitCommonControlsEx(&ic);
 WNDCLASSW wc{};wc.lpfnWndProc=proc;wc.hInstance=instance;wc.lpszClassName=L"NovaScreenStudioWindow";wc.hCursor=LoadCursorW(nullptr,IDC_ARROW);wc.hIcon=LoadIconW(nullptr,IDI_APPLICATION);wc.hbrBackground=CreateSolidBrush(RGB(247,249,252));RegisterClassW(&wc);
 RECT r{0,0,780,660};DWORD style=WS_OVERLAPPED|WS_CAPTION|WS_SYSMENU|WS_MINIMIZEBOX;AdjustWindowRect(&r,style,FALSE);
 HWND hwnd=CreateWindowW(wc.lpszClassName,L"NovaScreen Studio",style,CW_USEDEFAULT,CW_USEDEFAULT,r.right-r.left,r.bottom-r.top,nullptr,nullptr,instance,nullptr);
 if(!hwnd){if(SUCCEEDED(com))CoUninitialize();return 1;}ShowWindow(hwnd,show);UpdateWindow(hwnd);MSG m;while(GetMessageW(&m,nullptr,0,0)>0){if(!IsDialogMessageW(hwnd,&m)){TranslateMessage(&m);DispatchMessageW(&m);}}if(SUCCEEDED(com))CoUninitialize();return (int)m.wParam;
}
