#include <windows.h>
#include <stdio.h>
#include <tlhelp32.h>
/* dbgrun out.txt runs seconds cmdline */
static FILE *o; static struct{DWORD b,s;char n[64];}M[256];static int m;
static void mods(DWORD pid){HANDLE s=CreateToolhelp32Snapshot(TH32CS_SNAPMODULE|TH32CS_SNAPMODULE32,pid);MODULEENTRY32 e={sizeof e};m=0;if(Module32First(s,&e))do{M[m].b=(DWORD)e.modBaseAddr;M[m].s=e.modBaseSize;lstrcpynA(M[m].n,e.szModule,64);m++;}while(m<256&&Module32Next(s,&e));CloseHandle(s);}
static void at(const char*t,DWORD a){int i;for(i=0;i<m;i++)if(a>=M[i].b&&a<M[i].b+M[i].s){fprintf(o,"%s %08lx %s+%lx\n",t,a,M[i].n,a-M[i].b);return;}if(*t!=' ')fprintf(o,"%s %08lx ?\n",t,a);}
static void dump(HANDLE p,HANDLE t){CONTEXT c={0};DWORD st[1024],n=0,i;c.ContextFlags=CONTEXT_FULL;GetThreadContext(t,&c);fprintf(o,"eax %08lx ebx %08lx ecx %08lx edx %08lx esi %08lx edi %08lx ebp %08lx esp %08lx\n",c.Eax,c.Ebx,c.Ecx,c.Edx,c.Esi,c.Edi,c.Ebp,c.Esp);at("eip",c.Eip);ReadProcessMemory(p,(void*)c.Esp,st,sizeof st,&n);for(i=0;i<n/4;i++)at(" s",st[i]);}
int main(int c,char**v){int r,runs=atoi(v[2]);DWORD lim=atoi(v[3])*1000;o=fopen(v[1],"w");SetErrorMode(3);
for(r=0;r<runs;r++){STARTUPINFOA s={sizeof s};PROCESS_INFORMATION p;DEBUG_EVENT e;DWORD t0=GetTickCount(),x=0;int bad=0,live=1;char l[600];HANDLE T[256]={0};DWORD I[256];int k=0,i;
strcpy(l,v[4]);s.dwFlags=STARTF_USESTDHANDLES;s.hStdOutput=s.hStdError=CreateFileA("NUL",GENERIC_WRITE,3,0,OPEN_EXISTING,0,0);
if(!CreateProcessA(0,l,0,0,1,DEBUG_ONLY_THIS_PROCESS|CREATE_NO_WINDOW,0,0,&s,&p)){fprintf(o,"start %lu\n",GetLastError());break;}
while(live){DWORD st=DBG_CONTINUE;if(!WaitForDebugEvent(&e,1000)){if(GetTickCount()-t0>lim){TerminateProcess(p.hProcess,99);fprintf(o,"run %d timeout\n",r);lim+=0;t0=GetTickCount();}continue;}
switch(e.dwDebugEventCode){case CREATE_PROCESS_DEBUG_EVENT:T[k]=e.u.CreateProcessInfo.hThread;I[k++]=e.dwThreadId;break;case CREATE_THREAD_DEBUG_EVENT:if(k<256){T[k]=e.u.CreateThread.hThread;I[k++]=e.dwThreadId;}break;
case EXIT_PROCESS_DEBUG_EVENT:x=e.u.ExitProcess.dwExitCode;live=0;break;
case EXCEPTION_DEBUG_EVENT:{EXCEPTION_RECORD*q=&e.u.Exception.ExceptionRecord;if(q->ExceptionCode!=EXCEPTION_BREAKPOINT&&q->ExceptionCode!=0xc0000008){st=DBG_EXCEPTION_NOT_HANDLED;if(q->ExceptionCode!=0x406D1388&&q->ExceptionCode!=0xe06d7363&&(!e.u.Exception.dwFirstChance||bad++<4)){mods(p.dwProcessId);fprintf(o,"run %d chance %lu code %08lx info %lx %lx tid %lx\n",r,e.u.Exception.dwFirstChance,q->ExceptionCode,(DWORD)q->ExceptionInformation[0],(DWORD)q->ExceptionInformation[1],e.dwThreadId);at("at",(DWORD)q->ExceptionAddress);for(i=k-1;i>=0;i--)if(I[i]==e.dwThreadId){dump(p.hProcess,T[i]);break;}fflush(o);}}}}
ContinueDebugEvent(e.dwProcessId,e.dwThreadId,st);}
fprintf(o,"run %d exit %lx ms %lu\n",r,x,GetTickCount()-t0);fflush(o);CloseHandle(p.hProcess);CloseHandle(p.hThread);CloseHandle(s.hStdOutput);}
fclose(o);return 0;}
