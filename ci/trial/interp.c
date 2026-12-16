#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <sys/socket.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <unistd.h>
static void script(const char*what,const char*interp){ int f=open("script",O_CREAT|O_TRUNC|O_WRONLY,0755); dprintf(f,"#!%s\n",interp); close(f); pid_t p=fork(); if(!p){ execl("script","script",(char*)0); printf("%s: errno %d\n",what,errno); fflush(stdout); _exit(1);} int st; waitpid(p,&st,0); printf("%s ended %x\n",what,st); fflush(stdout);}
int main(int c,char**v){ setvbuf(stdout,0,_IONBF,0); if(c>1){puts("ran");return 0;}
 mkdir("/tmp/interp",0755); chdir("/tmp/interp"); int in=open("/proc/self/exe",O_RDONLY),out=open("prog",O_CREAT|O_TRUNC|O_WRONLY,0755); char b[65536]; int n; while((n=read(in,b,sizeof b))>0) write(out,b,n); close(in); close(out);
 int prog=open("prog",O_PATH),dir=open(".",O_RDONLY); char t[99]; 
 script("plain","/tmp/interp/prog"); script("cwd","/proc/self/cwd/prog"); sprintf(t,"/proc/self/fd/%d",prog); script("fd",t); sprintf(t,"/proc/self/fd/%d/prog",dir); script("dir fd",t); script("exe","/proc/self/exe"); script("root","/proc/self/root/tmp/interp/prog"); sprintf(t,"/proc/%d/fd/%d",getpid(),prog); script("parent fd",t); sprintf(t,"/proc/%d/cwd/prog",getpid()); script("parent cwd",t); script("null","/dev/null"); sprintf(t,"/dev/fd/%d",prog); script("dev fd",t); symlink("/proc/self/cwd/prog","ln"); script("symlink","ln"); script("none","/proc/self/fd/99"); script("pipe dir","/proc/self/cwd");
 // a directory below one nobody may search
 mkdir("shut",0755); mkdir("shut/in",0755); close(open("shut/in/f",O_CREAT|O_RDWR,0666)); chmod("shut/in/f",0666); int in2=open("shut/in",O_PATH); chmod("shut",0); pid_t p=fork(); if(!p){ if(!getuid()) setresuid(65534,65534,65534); sprintf(t,"/proc/self/fd/%d/f",in2); int f=open(t,O_RDONLY); printf("open below a shut directory: %d\n",f<0?-errno:0); struct stat st; printf("stat: %d\n",stat(t,&st)?-errno:0); f=openat(in2,"f",O_RDONLY); printf("openat: %d\n",f<0?-errno:0); _exit(0);} wait(0); chmod("shut",0755); system("true");
 unlink("shut/in/f");rmdir("shut/in");rmdir("shut");unlink("ln");unlink("prog");unlink("script");chdir("/");rmdir("/tmp/interp"); }
