#include <windows.h>
#include <stdio.h>
#include <string.h>
#include <psapi.h>
static struct{DWORD b,e;char n[64];}m[256];static int nm;
int main(void){STARTUPINFOA si={sizeof si};PROCESS_INFORMATION pi;DEBUG_EVENT ev;setvbuf(stdout,0,_IONBF,0);char*c=strchr(GetCommandLineA(),' ');int first=1;
while(*c==' ')c++;
if(!CreateProcessA(0,c,0,0,1,DEBUG_ONLY_THIS_PROCESS,0,0,&si,&pi))return printf("cp %lu\n",GetLastError());
while(WaitForDebugEvent(&ev,INFINITE)){DWORD cont=DBG_CONTINUE;
 if(ev.dwDebugEventCode==LOAD_DLL_DEBUG_EVENT||ev.dwDebugEventCode==CREATE_PROCESS_DEBUG_EVENT){HANDLE f=ev.dwDebugEventCode==LOAD_DLL_DEBUG_EVENT?ev.u.LoadDll.hFile:ev.u.CreateProcessInfo.hFile;DWORD b=(DWORD)(ev.dwDebugEventCode==LOAD_DLL_DEBUG_EVENT?ev.u.LoadDll.lpBaseOfDll:ev.u.CreateProcessInfo.lpBaseOfImage);IMAGE_DOS_HEADER d;IMAGE_NT_HEADERS32 h;IMAGE_EXPORT_DIRECTORY x;SIZE_T r;
  ReadProcessMemory(pi.hProcess,(void*)b,&d,sizeof d,&r);ReadProcessMemory(pi.hProcess,(void*)(b+d.e_lfanew),&h,sizeof h,&r);
  m[nm].b=b;m[nm].e=b+h.OptionalHeader.SizeOfImage;strcpy(m[nm].n,"exe");
  if(h.OptionalHeader.DataDirectory[0].VirtualAddress){ReadProcessMemory(pi.hProcess,(void*)(b+h.OptionalHeader.DataDirectory[0].VirtualAddress),&x,sizeof x,&r);ReadProcessMemory(pi.hProcess,(void*)(b+x.Name),m[nm].n,63,&r);}
  if(nm<255)nm++;if(f)CloseHandle(f);}
 else if(ev.dwDebugEventCode==OUTPUT_DEBUG_STRING_EVENT){char t[600]={0};SIZE_T r;int n=ev.u.DebugString.nDebugStringLength;if(n>599)n=599;if(!ev.u.DebugString.fUnicode){ReadProcessMemory(pi.hProcess,ev.u.DebugString.lpDebugStringData,t,n,&r);printf("ODS %s\n",t);}}
 else if(ev.dwDebugEventCode==EXCEPTION_DEBUG_EVENT){DWORD code=ev.u.Exception.ExceptionRecord.ExceptionCode;
  if(code==0x80000003&&first)first=0;else if(code==0x80000003){CONTEXT x={CONTEXT_FULL};DWORD s[600];SIZE_T r=0;int j,k,o=0;HANDLE t=OpenThread(THREAD_ALL_ACCESS,0,ev.dwThreadId);GetThreadContext(t,&x);CloseHandle(t);ReadProcessMemory(pi.hProcess,(void*)x.Esp,s,sizeof s,&r);printf("BRK");for(j=0;j<600&&o<5;j++)for(k=0;k<nm;k++)if(s[j]>m[k].b+0x1000&&s[j]<m[k].e&&strstr(m[k].n,"d3d")){BYTE q[6]={0};ReadProcessMemory(pi.hProcess,(void*)(s[j]-6),q,6,&r);if(q[1]==0xe8||q[0]==0xff||q[3]==0xff||q[4]==0xff){printf(" %s+%lx",m[k].n,s[j]-m[k].b);o++;}}printf("\n");}else{cont=DBG_EXCEPTION_NOT_HANDLED;if(code==0x80000003||code==0xc0000005||code==0xc0000409){CONTEXT x={CONTEXT_FULL};DWORD s[1500];SIZE_T r=0;int i,k,o=0;HANDLE t=OpenThread(THREAD_ALL_ACCESS,0,ev.dwThreadId);GetThreadContext(t,&x);printf("EXC %lx eip %lx info %lx %lx\n",code,x.Eip,ev.u.Exception.ExceptionRecord.ExceptionInformation[0],ev.u.Exception.ExceptionRecord.ExceptionInformation[1]);
   for(i=1500;i>16&&!ReadProcessMemory(pi.hProcess,(void*)x.Esp,s,i*4,&r);i-=16);for(k=0;k<nm;k++)if(x.Eip>=m[k].b&&x.Eip<m[k].e)printf(" %s+%lx\n",m[k].n,x.Eip-m[k].b);
   for(int j=0;j<i&&o<70;j++)for(k=0;k<nm;k++)if(s[j]>m[k].b+0x1000&&s[j]<m[k].e){BYTE q[6]={0};ReadProcessMemory(pi.hProcess,(void*)(s[j]-6),q,6,&r);if(q[1]==0xe8||q[0]==0xff||q[3]==0xff||q[4]==0xff||q[2]==0xff){printf(" %s+%lx\n",m[k].n,s[j]-m[k].b);o++;}}
   fflush(stdout);TerminateProcess(pi.hProcess,3);}}}
 else if(ev.dwDebugEventCode==EXIT_PROCESS_DEBUG_EVENT){ContinueDebugEvent(ev.dwProcessId,ev.dwThreadId,cont);break;}
 ContinueDebugEvent(ev.dwProcessId,ev.dwThreadId,cont);}
printf("done\n");return 0;}
