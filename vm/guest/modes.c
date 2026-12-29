#include <windows.h>
#include <stdio.h>
#include <d3d9.h>
int main(void){
 DEVMODEA m; int i,n=0; 
 for(i=0;;i++){memset(&m,0,sizeof m);m.dmSize=sizeof m; if(!EnumDisplaySettingsA(0,i,&m))break; printf("gdi %lux%lux%lu@%lu fixed %lu\n",m.dmPelsWidth,m.dmPelsHeight,m.dmBitsPerPel,m.dmDisplayFrequency,m.dmDisplayFixedOutput);n++;}
 printf("gdi count %d\n",n);
 IDirect3D9*d=Direct3DCreate9(32); D3DFORMAT f[]={22,23,24,21}; 
 for(i=0;i<4;i++){UINT c=IDirect3D9_GetAdapterModeCount(d,0,f[i]),k; printf("d3d9 fmt %d count %u\n",f[i],c); for(k=0;k<c;k++){D3DDISPLAYMODE x; IDirect3D9_EnumAdapterModes(d,0,f[i],k,&x); printf("  %ux%u@%u f%d\n",x.Width,x.Height,x.RefreshRate,x.Format);}}
 {HMODULE h=LoadLibraryA("d3d8.dll"); void**(WINAPI*c8)(UINT)=(void*)GetProcAddress(h,"Direct3DCreate8"); void**p=c8(220); void**v=*(void***)p;
  UINT(WINAPI*cnt)(void*,UINT)=v[6]; HRESULT(WINAPI*en)(void*,UINT,UINT,D3DDISPLAYMODE*)=v[7]; UINT c=cnt(p,0),k; printf("d3d8 count %u\n",c); for(k=0;k<c;k++){D3DDISPLAYMODE x; en(p,0,k,&x); printf("  %ux%u@%u f%d\n",x.Width,x.Height,x.RefreshRate,x.Format);}}
 return 0;}
