#include <windows.h>
#include <stdio.h>
/* trun list.txt outdir seconds [upload url] */
int main(int c,char**v){FILE*f=fopen(v[1],"r");char l[512],o[600],cmd[1200];DWORD lim=atoi(v[3])*1000,t0;SECURITY_ATTRIBUTES sa={sizeof sa,0,1};CreateDirectoryA(v[2],0);SetErrorMode(3);
while(fgets(l,512,f)){PROCESS_INFORMATION p;STARTUPINFOA s={sizeof s};HANDLE h;DWORD w,x=0;char*q;l[strcspn(l,"\r\n")]=0;if(!*l)continue;{char n[512];strcpy(n,l);for(q=n;*q;q++)if(*q==' ')*q='.';q=strstr(n,".exe.");if(q)memmove(q,q+4,strlen(q+4)+1);sprintf(o,"%s\\%s.txt",v[2],n);
h=CreateFileA(o,GENERIC_WRITE,FILE_SHARE_READ|FILE_SHARE_WRITE,&sa,CREATE_ALWAYS,0,0);s.dwFlags=STARTF_USESTDHANDLES;s.hStdOutput=s.hStdError=h;t0=GetTickCount();
HANDLE j=CreateJobObjectA(0,0);
if(!CreateProcessA(0,l,0,0,1,CREATE_SUSPENDED|CREATE_NO_WINDOW,0,0,&s,&p)){DWORD k;sprintf(cmd,"\r\nTRUN start error %lu\r\n",GetLastError());WriteFile(h,cmd,strlen(cmd),&k,0);CloseHandle(h);}
else{DWORD k;AssignProcessToJobObject(j,p.hProcess);ResumeThread(p.hThread);w=WaitForSingleObject(p.hProcess,lim);if(w){TerminateJobObject(j,99);TerminateProcess(p.hProcess,99);WaitForSingleObject(p.hProcess,5000);}GetExitCodeProcess(p.hProcess,&x);SetFilePointer(h,0,0,FILE_END);sprintf(cmd,"\r\nTRUN %s exit %lx ms %lu\r\n",w?"TIMEOUT":"done",x,GetTickCount()-t0);WriteFile(h,cmd,strlen(cmd),&k,0);CloseHandle(p.hProcess);CloseHandle(p.hThread);CloseHandle(h);}
CloseHandle(j);if(c>4){PROCESS_INFORMATION p2;STARTUPINFOA s2={sizeof s2};sprintf(cmd,"curl -s -T %s %s/%s.txt",o,v[4],n);if(CreateProcessA(0,cmd,0,0,0,CREATE_NO_WINDOW,0,0,&s2,&p2)){WaitForSingleObject(p2.hProcess,10000);CloseHandle(p2.hProcess);CloseHandle(p2.hThread);}}}}
return 0;}
