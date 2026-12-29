#include <windows.h>
#include <stdio.h>
#include <d3d9.h>
/* argv: list of WxH; fullscreen device reset through each, 40 frames of moving stripes each, presents logged */
static LRESULT CALLBACK wp(HWND w,UINT m,WPARAM a,LPARAM b){ if(m==WM_CLOSE)return 0; return DefWindowProcA(w,m,a,b);}
static void say(const char*f,...){char b[256];va_list v;va_start(v,f);wvsprintfA(b,f,v);va_end(v);printf("%lu %s\n",GetTickCount(),b);fflush(stdout);}
static void pump(void){MSG m;while(PeekMessageA(&m,0,0,0,1)){TranslateMessage(&m);DispatchMessageA(&m);}}
int main(int c,char**v){
 WNDCLASSA k={0};k.lpfnWndProc=wp;k.lpszClassName="fsw";k.hbrBackground=GetStockObject(BLACK_BRUSH);RegisterClassA(&k);
 int i,f,w,h,n=atoi(v[1]);D3DPRESENT_PARAMETERS p={0};sscanf(v[2],"%dx%d",&w,&h);
 HWND W=CreateWindowA("fsw","fsw",WS_POPUP|WS_VISIBLE,0,0,w,h,0,0,0,0);
 IDirect3D9*d=Direct3DCreate9(32);IDirect3DDevice9*D=0;
 p.BackBufferWidth=w;p.BackBufferHeight=h;p.BackBufferFormat=22;p.BackBufferCount=1;p.SwapEffect=D3DSWAPEFFECT_DISCARD;p.hDeviceWindow=W;p.PresentationInterval=D3DPRESENT_INTERVAL_ONE;
 HRESULT r=IDirect3D9_CreateDevice(d,0,1,W,D3DCREATE_SOFTWARE_VERTEXPROCESSING,&p,&D);say("create %dx%d %08lx",w,h,r);
 for(i=2;i<c&&D;i++){
  if(i>2){sscanf(v[i],"%dx%d",&w,&h);p.BackBufferWidth=w;p.BackBufferHeight=h;r=IDirect3DDevice9_Reset(D,&p);say("reset %dx%d %08lx",w,h,r);SetWindowPos(W,0,0,0,w,h,SWP_NOZORDER);}
  for(f=0;f<n;f++){pump();D3DRECT q={(f*8)%w,0,(f*8)%w+40,h};IDirect3DDevice9_Clear(D,0,0,1,0xff00a000,1,0);IDirect3DDevice9_Clear(D,1,&q,1,0xffff0000,1,0);r=IDirect3DDevice9_Present(D,0,0,0,0);if(r){say("present %08lx",r);break;}}
  RECT a;GetWindowRect(W,&a);say("window %ld,%ld-%ld,%ld screen %dx%d",a.left,a.top,a.right,a.bottom,GetSystemMetrics(0),GetSystemMetrics(1));
 }
 say("done");return 0;}
