// Benchmarks: SHIM=/path/noput.so for dbg.sh, newgame.sh and scene.sh. Mesa shows frames on Xvfb by copying them out of GPU
// memory through the X socket, about 19 ms of kernel time a frame that no phone pays; this sends one pixel instead.
// (dbg.sh png reads the back buffer and still works.) Build: cc -shared -fPIC -O1 -o noput.so noput.c
#define _GNU_SOURCE
#include <dlfcn.h>
#include <stdint.h>
typedef struct{unsigned s;}C;
#define F(n) C n(void*c,uint8_t f,uint32_t d,uint32_t g,uint16_t w,uint16_t h,int16_t x,int16_t y,uint8_t l,uint8_t dep,uint32_t len,const uint8_t*p){ \
 static C(*r)(void*,uint8_t,uint32_t,uint32_t,uint16_t,uint16_t,int16_t,int16_t,uint8_t,uint8_t,uint32_t,const uint8_t*); if(!r)r=dlsym(dlopen("libxcb.so.1",RTLD_NOW),#n); \
 return r(c,f,d,g,1,1,x,y,l,dep,4,p);}
F(xcb_put_image) F(xcb_put_image_checked)
