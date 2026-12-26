/* files <kind> <n>: the time of n of the same calls on files of /proc, in 0.1 us. */
typedef unsigned long u64;
static inline long sc4(long n,long a,long b,long c,long d){long r;register long r10 __asm__("r10")=d;__asm__ volatile("syscall":"=a"(r):"a"(n),"D"(a),"S"(b),"d"(c),"r"(r10):"rcx","r11","memory");return r;}
static inline long sc5(long n,long a,long b,long c,long d,long e){long r;register long r10 __asm__("r10")=d;register long r8 __asm__("r8")=e;__asm__ volatile("syscall":"=a"(r):"a"(n),"D"(a),"S"(b),"d"(c),"r"(r10),"r"(r8):"rcx","r11","memory");return r;}
#define sc(n,a,b,c) sc4(n,(long)(a),(long)(b),(long)(c),0)
static u64 ns(void){long t[2];sc(228,1,t,0);return t[0]*1000000000ul+t[1];}
static char buf[32768],b[32];
static void ok(long r){if(r<0)sc(231,1,0,0);}
static void look(const char*p,int what){long f=sc(2,p,0,0);ok(f);if(what=='l')while(sc(217,f,buf,32768)>0);else if(what=='r')ok(sc(0,f,buf,4096));else ok(sc(5,f,buf,0));sc(3,f,0,0);}
__attribute__((used)) void start(long*sp){char**a=(char**)(sp+1);long N=0;char*k=a[1];for(char*s=a[2];*s;s++)N=N*10+*s-'0';
 if(k[0]=='F')for(int i=0;i<900;i++)ok(sc(32,0,0,0));
 u64 t=ns();
 for(long i=0;i<N;i++)switch(k[0]){
  case 'g':sc(39,0,0,0);break;                    /* getpid */
  case 's':ok(sc(4,"/proc/self/stat",buf,0));break; /* stat of a process's file */
  case 'u':ok(sc(4,"/proc/uptime",buf,0));break;
  case 'k':ok(sc(4,"/proc/sys/kernel/ostype",buf,0));break;
  case 'o':look("/proc/self/stat",'f');break;     /* open, fstat, close */
  case 'r':look("/proc/loadavg",'r');break;       /* open, read, close */
  case 'd':look("/proc/self",'f');break;
  case 'c':look("/proc/self/fd",'f');break;     /* counts them at each fstat */
  case 'n':look("/proc/net/dev",'f');break;
  case 'l':look("/proc/self",'l');break;          /* its listing */
  case 'F':look("/proc/self/fd",'l');break;       /* a listing of 900 */
  case 'i':look("/proc/self/fdinfo/0",'r');break; /* open, read, close */
  case 'j':look("/proc/self/fdinfo/0",'f');break; /* open, fstat, close */
  case 'a':ok(sc(21,"/tmp",7,0));break;           /* access */
  case 'e':sc(21,"/proc/self/exe",4,0);break;
  case 'w':sc(21,"/proc/self/exe",2,0);break;
  case 'q':{static long f;if(!f)ok(f=sc(2,"/proc/self/fdinfo/0",0,0));ok(sc4(17,f,(long)buf,4096,0));}break; /* read again */
  case 'Q':{static long f;if(!f){ok(sc(33,sc(2,"/m/f",0,0),9,0));ok(f=sc(2,"/proc/self/fdinfo/9",0,0));}ok(sc4(17,f,(long)buf,4096,0));}break; /* read again, of a file of the host's */
  case 'I':{static long f;if(!f)ok(f=sc(33,sc(2,"/m/f",0,0),9,0));look("/proc/self/fdinfo/9",'r');}break; /* open, read, close */
  /* A file of a mounted host directory: read, write, pread and lseek. */
  case 'R':{static long f;if(!f)ok(f=sc(2,"/m/f",0,0));ok(sc(0,f,buf,64));}break;
  case 'B':{static long f;if(!f)ok(f=sc(2,"/m/f",0,0));if(!(i%2000))ok(sc(8,f,0,0));ok(sc(0,f,buf,4096));}break;
  case 'W':{static long f;if(!f)ok(f=sc(2,"/m/w",01102,0600));ok(sc(1,f,buf,64));}break;
  case 'P':{static long f;if(!f)ok(f=sc(2,"/m/f",0,0));ok(sc4(17,f,(long)buf,64,i&4095));}break;
  case 'L':{static long f;if(!f)ok(f=sc(2,"/m/f",0,0));ok(sc(8,f,i&4095,0));}break;
  case 'm':{static long f;if(!f)ok(f=sc(2,"/proc/self/maps",0,0));ok(sc4(17,f,(long)buf,4096,0));}break;
  case 'M':{static long f;if(!f)ok(f=sc(2,"/proc/self/maps",0,0));sc(8,f,0,0);while(sc(0,f,buf,64)>0);}break; /* in pieces */
  case 'x':{static long f;if(!f)ok(f=sc(2,"/proc/self/smaps",0,0));sc(8,f,0,0);while(sc(0,f,buf,32768)>0);}break;
  case 'X':{static long f;if(!f)ok(f=sc(2,"/proc/self/smaps",0,0));sc(8,f,0,0);while(sc(0,f,buf,64)>0);}break;
  case 'b':{static long f;if(!f)ok(f=sc(2,"/proc/self/numa_maps",0,0));sc(8,f,0,0);while(sc(0,f,buf,32768)>0);}break;
  case 'N':{static long f;if(!f)ok(f=sc(2,"/proc/self/numa_maps",0,0));sc(8,f,0,0);while(sc(0,f,buf,64)>0);}break;
  case 'C':{long f=sc(2,"/proc/self/cmdline",0,0);ok(f);while(sc(0,f,buf,4096)>0);sc(3,f,0,0);}break;
  case 'S':{long f=sc(2,"/proc/self/stat",0,0);ok(f);while(sc(0,f,buf,4096)>0);sc(3,f,0,0);}break;
  case 'T':ok(sc(4,"/proc/self/task",buf,0));break;
  /* Opened and closed. */
  case 'O':{long f=sc(2,"/proc/self/stat",0,0);ok(f);sc(3,f,0,0);}break;
  case 'V':{long f=sc(2,"/proc/loadavg",0,0);ok(f);sc(3,f,0,0);}break;
  case 'Y':{long f=sc(2,"/proc/sys/kernel/ostype",0,0);ok(f);sc(3,f,0,0);}break;
  case 'D':{long f=sc(2,"/proc/self/fd",0,0);ok(f);sc(3,f,0,0);}break;
  case 'z':{long f=sc(2,"/dev/null",0,0);ok(f);sc(3,f,0,0);}break;
  case 'E':{long f=sc(2,"/tmp",0,0);ok(f);sc(3,f,0,0);}break;
  /* A message queue: opened and closed, a message sent and taken, one made and unlinked. */
  case 'A':{static long q;if(!q)ok(q=sc4(240,(long)"q",0102,0600,0));long f=sc4(240,(long)"q",0,0,0);ok(f);sc(3,f,0,0);}break;
  case 'G':{static long q;if(!q)ok(q=sc4(240,(long)"q",0102,0600,0));ok(sc5(242,q,(long)"m",1,0,0));ok(sc5(243,q,(long)buf,8192,0,0));}break;
  case 'H':{long f=sc4(240,(long)"h",0102,0600,0);ok(f);sc(3,f,0,0);ok(sc(241,"h",0,0));}break;
  /* Read again. */
  case 'Z':{static long f;if(!f)ok(f=sc(2,"/dev/zero",0,0));ok(sc(0,f,buf,64));}break;
  case 'v':{static long f;if(!f)ok(f=sc(2,"/proc/loadavg",0,0));ok(sc4(17,f,(long)buf,4096,0));}break;
  case 't':ok(sc(4,"/tmp",buf,0));break;}
 t=(ns()-t)/100;int m=31;b[m]='\n';do b[--m]='0'+t%10;while(t/=10);
 sc(1,1,b+m,32-m);sc(231,0,0,0);}
__asm__(".globl _start\n_start: mov %rsp,%rdi\nand $-16,%rsp\ncall start\n");
