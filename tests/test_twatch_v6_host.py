"""Host tests for the actual V6 carousel and RTC/RPC paths (requires cc)."""
from pathlib import Path
import tempfile
import subprocess
import os

ROOT = Path(__file__).resolve().parents[1]
MAIN = ROOT / 'main'


def fn(source, name):
    start = source.index(name)
    return source[start:source.index('\n}', start) + 2]


def compile_run(source, include):
    with tempfile.TemporaryDirectory() as tmp:
        tmp = Path(tmp)
        (tmp / 'test.c').write_text(source)
        (tmp / 'display_hw.h').write_text('#include <stdint.h>\n')
        subprocess.run(['cc', '-std=gnu11', '-O1', '-g', '-Wall', '-Wextra', '-Werror',
                        '-fsanitize=undefined', '-I', str(tmp), '-I', str(include),
                        str(tmp/'test.c'), '-o', str(tmp/'test')], check=True)
        subprocess.run([str(tmp/'test')], check=True)


def graphics():
    source = r'''
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
typedef uint16_t color_t;
typedef struct { uint16_t x1,y1,x2,y2; } dispWin_t;
typedef struct { void* selectables; } gui_activity_t;
typedef struct { bool is_first_render; dispWin_t padded_constraints; } gui_view_node_t;
static gui_activity_t* current_activity;
static const color_t GUI_BLOCKSTREAM_UNHIGHTLIGHTED_DEFAULT=0x494a;
#define CONFIG_DISPLAY_FULL_FRAME_BUFFER 1
#define CONFIG_DISPLAY_WIDTH 240
#define CONFIG_DISPLAY_HEIGHT 240
static const dispWin_t GUI_DISPLAY_WINDOW = {0, 0, 240, 240};
static color_t fb_store[240*240+2];
static color_t* display_hw_get_buffer(void) { return fb_store+1; }
#define CANARY 0x5aa5
#define TFT_BLACK 0
#define TFT_WHITE 0xffff
#define TFT_LIGHTGREY 0x18c6
#define TFT_DARKGREY 0xef7b
#define JADE_ASSERT assert
#define JADE_SEMAPHORE_TAKE(x) ((void)0)
#define JADE_SEMAPHORE_GIVE(x) ((void)0)
#define pdMS_TO_TICKS(x) (x)
#define pdTICKS_TO_MS(x) (x)
#define TWATCH_APPROVAL_SAMPLE_MS 250
typedef unsigned TickType_t;
static unsigned twatch_activity_generation;
static bool waking;
static bool idletimer_register_activity(bool activity) { assert(activity); return waking; }
static void twatch_haptic_click(void) {}
static dispWin_t allowed = {0, 49, 240, 189};
static void display_fill_rect(int x,int y,int w,int h,color_t c) {
    assert(w>0 && h>0 && x>=allowed.x1 && y>=allowed.y1);
    assert(x+w<=allowed.x2 && y+h<=allowed.y2);
    for(int row=y;row<y+h;row++) for(int col=x;col<x+w;col++) display_hw_get_buffer()[row*240+col]=c;
}
static color_t test_theme=0x4c04;
static color_t gui_get_highlight_color(void) { return test_theme; }
#include "twatch_fluid_gui.inc"
typedef struct {
    gui_activity_t* activity;
    unsigned generation, start, last_sample;
    uint16_t x,y,last_x,last_y;
    bool is_pressed,fluid_home_press,is_done;
} touch_press_t;
static touch_press_t touch_press;
'''
    gui = (MAIN/'gui.c').read_text()
    source += fn(gui, 'static void twfluid_cancel_press(void)') + '\n'
    source += fn(gui, 'static bool twfluid_touch(') + '\n'
    source += r'''
static void check_canary(void) {
    assert(fb_store[0]==CANARY && fb_store[240*240+1]==CANARY);
    for(int row=0; row<240; ++row) for(int col=0;col<240;++col) {
        if(row>=allowed.y1 && row<allowed.y2 && col>=allowed.x1 && col<allowed.x2) continue;
        assert(display_hw_get_buffer()[row*240+col]==CANARY);
    }
}
static void settle(void) {
    for(int i=0;i<80;i++) twfluid_update();
    assert(twatch_fluid_settled(&twfluid));
    assert(twfluid.pos>=0 && twfluid.pos<TWATCH_FLUID_CYCLE);
    check_canary();
}
static int index_of(void) { return twatch_fluid_wrap(twatch_fluid_round(twfluid.pos)); }
static void sample(int x,int y,bool pressed,unsigned ms) {
    assert(twfluid_touch(x,y,pressed,ms)); twfluid_update(); check_canary();
}
static void save_preview(void) {
    const char* p=getenv("TWATCH_V6_PREVIEW"); if(!p) return;
    FILE* f=fopen(p,"wb"); assert(f);
    fprintf(f,"P6\n240 140\n255\n");
    for(int y=49;y<189;++y) for(int x=0;x<240;++x) {
        uint16_t v=twfluid_swap565(display_hw_get_buffer()[y*240+x]);
        const unsigned char rgb[]={ (unsigned char)((v>>11)*255/31), (unsigned char)(((v>>5)&63)*255/63), (unsigned char)((v&31)*255/31) };
        fwrite(rgb,1,3,f);
    }
    fclose(f);
}
int main(void) {
    for(size_t i=0;i<sizeof(fb_store)/sizeof(fb_store[0]);++i) fb_store[i]=CANARY;
    gui_activity_t home={0}, other={0};
    gui_view_node_t area={.padded_constraints=allowed};
    const char* labels[4]={"Set Up Jade","Options","Security","Watch Mode"};
    gui_twatch_fluid_register(&home,&area);
    gui_twatch_fluid_set_labels(labels);
    current_activity=&home; ++twatch_activity_generation;
    twfluid_activity_changed(); assert(twfluid_update()); check_canary();
    assert(gui_twatch_fluid_take_open()==-1);
    assert(twfluid_mix(0x4c04,0xffff,0)==0x4c04);
    assert(twfluid_mix(0x4c04,0xffff,255)==0xffff);
    assert(twfluid_mix(0,0xffff,128)==0x1084);
    assert(twfluid_find_label("Set Up Jade") && twfluid_find_label("Lock & Watch"));
    assert(twfluid_find_label("Security") && !twfluid_find_label("unknown"));
    save_preview();
    // Exactly one center selection, release coordinates deliberately zero.
    sample(120,100,true,0); sample(0,0,false,80);
    assert(gui_twatch_fluid_take_open()==0 && gui_twatch_fluid_take_open()==-1);
    // Wake-only tap cannot open or move.
    waking=true; sample(120,100,true,100); waking=false; sample(0,0,false,180);
    assert(gui_twatch_fluid_take_open()==-1 && index_of()==0);
    // Side tap scrolls without opening.
    sample(220,100,true,200); sample(0,0,false,250); settle();
    assert(gui_twatch_fluid_take_open()==-1 && index_of()==1);
    // Drag follows the finger and wraps.
    gui_twatch_fluid_set_labels(labels); twfluid_update();
    sample(40,100,true,260); sample(150,100,true,460); sample(0,0,false,490); settle();
    assert(index_of()==3 && gui_twatch_fluid_take_open()==-1);
    // Vertical swipe, pips, sample gap and leaving area cannot select.
    sample(120,60,true,500); sample(120,100,true,550); sample(0,0,false,580);
    sample(120,180,true,600); sample(0,0,false,650);
    sample(120,100,true,700); sample(0,0,false,1100);
    sample(120,100,true,1200); sample(120,220,true,1250); sample(0,0,false,1300);
    settle(); assert(gui_twatch_fluid_take_open()==-1);
    // A held gesture across activity changes is consumed instead of forwarded.
    sample(120,100,true,1400); current_activity=&other; ++twatch_activity_generation; twfluid_activity_changed();
    assert(!twfluid_update());
    current_activity=&home; ++twatch_activity_generation; twfluid_activity_changed();
    sample(0,0,false,1450); assert(gui_twatch_fluid_take_open()==-1);
    // Pending open discarded when activity switches.
    sample(120,100,true,1500); sample(0,0,false,1550);
    current_activity=&other; ++twatch_activity_generation; twfluid_activity_changed();
    assert(gui_twatch_fluid_take_open()==-1);
    current_activity=&home; ++twatch_activity_generation; twfluid_activity_changed();
    assert(gui_twatch_fluid_take_open()==-1);
    // Touch during animation cannot open another card.
    twatch_fluid_step(&twfluid,1); twfluid_update();
    sample(120,100,true,1600); sample(0,0,false,1650); settle();
    assert(gui_twatch_fluid_take_open()==-1);
    const color_t themes[]={0x4c04,0xe0d3,0xd318,0xa210,0xb294};
    for(size_t i=0;i<5;++i) {
        test_theme=themes[i]; twfluid_dirty=true; twatch_fluid_step(&twfluid,1); settle();
    }
    // Clipped framebuffer boundary.
    for(size_t i=0;i<sizeof(fb_store)/sizeof(fb_store[0]);++i) fb_store[i]=CANARY;
    allowed.x1=20; allowed.x2=220; area.padded_constraints=allowed; twfluid_dirty=true;
    assert(twfluid_update()); check_canary();
    puts("V6 graphics: 240x240 buffer bounds, themes, wrap, gesture isolation PASS");
}
'''
    compile_run(source, MAIN)


def time_policy():
    hardware = (MAIN/'power/twatchs3.inc').read_text()
    rtc = hardware[hardware.index('static i2c_master_dev_handle_t twatch_rtc;'):
                   hardware.index('// T-Watch S3: AXP2101 IRQ')]
    rpc_src = (MAIN/'process/process_utils.c').read_text()
    rpc = '\n'.join(fn(rpc_src, name) for name in (
        'static int params_set_epoch_time_impl(', 'int params_set_epoch_time(',
        'int params_set_optional_auth_epoch_time('))
    source = r'''
#define _DEFAULT_SOURCE
#include <assert.h>
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <sys/time.h>
#include "twatch_time_policy.h"
#define CONFIG_BOARD_TYPE_TTGO_TWATCHS3 1
typedef int i2c_master_dev_handle_t;
#define ESP_OK 0
typedef int esp_err_t;
#define JADE_LOGW(...) ((void)0)
#define pdTRUE 1
#define pdMS_TO_TICKS(x) (x)
static int i2c_mutex=1;
static bool bus_ok=true, fail_storage=false, fail_calendar=false;
static uint8_t regs[3][256];
static uint32_t marker;
static unsigned writes, stored;
static time_t clock_now;
static time_t fake_time(time_t* out) { if(out) *out=clock_now; return clock_now; }
static int fake_settimeofday(const struct timeval* tv,const void* tz) { (void)tz; clock_now=tv->tv_sec;return 0; }
#define time fake_time
#define settimeofday fake_settimeofday
static int xSemaphoreTake(int mutex,unsigned t){(void)mutex;(void)t;return bus_ok;}
static void xSemaphoreGive(int mutex){(void)mutex;}
static int i2c_master_transmit_receive(int dev,const uint8_t* reg,size_t n,uint8_t* data,size_t len,unsigned timeout){
 (void)timeout;assert(n==1);assert(dev>=1&&dev<=3);
 if(!bus_ok)return -1;
 memcpy(data,&regs[dev-1][*reg],len);return ESP_OK;
}
static int i2c_master_transmit(int dev,const uint8_t* buf,size_t n,unsigned timeout){
 (void)timeout;if(!bus_ok||(fail_calendar&&buf[0]==2))return -1;
 assert(n>=2);memcpy(&regs[dev-1][buf[0]],buf+1,n-1);++writes;
 return ESP_OK;
}
static uint32_t storage_get_twatch_rtc_sync(void){return marker;}
static bool storage_set_twatch_rtc_sync(uint32_t value){if(fail_storage)return false;marker=value;++stored;return true;}
typedef struct { bool valid; uint64_t epoch; } CborValue;
#define JADE_ASSERT assert
#define JADE_INIT_OUT_PPTR(p) do { assert(p); *(p)=NULL; } while(0)
#define CBOR_RPC_BAD_PARAMETERS 1
#define CBOR_RPC_INTERNAL_ERROR 2
static bool rpc_get_uint64(const char* key,CborValue* p,uint64_t* out) {
 assert(!strcmp(key,"epoch")); if(!p->valid)return false; *out=p->epoch;return true;
}
'''
    source += rtc + '\n' + rpc
    source += r'''
static void reset(void) {
 memset(regs,0,sizeof(regs));twatch_rtc=1;twatch_motion=2;
 bus_ok=true;fail_storage=fail_calendar=false;marker=stored=writes=0;clock_now=0;
}
static int host(uint64_t t) { CborValue p={true,t};const char* error=NULL;return params_set_epoch_time(&p,&error); }
static int optional(uint64_t t) { CborValue p={true,t};const char* error=NULL;return params_set_optional_auth_epoch_time(&p,&error); }
int main(void) {
 const uint64_t t=1797931449;
 uint64_t epoch=0;uint32_t readback=0;
 assert(twatch_time_calendar(2024,2,29,23,59,&epoch));
 assert(epoch==1709251140);
 assert(!twatch_time_calendar(2025,2,29,0,0,&epoch));
 assert(!twatch_time_calendar(2026,0,1,0,0,&epoch));
 assert(!twatch_time_calendar(2099,12,31,24,0,&epoch));
 assert(twatch_time_calendar(2020,1,1,0,0,&epoch)&&epoch==TWATCH_RTC_MIN_EPOCH);
 assert(twatch_time_valid(TWATCH_RTC_MAX_EPOCH)&&!twatch_time_valid(UINT64_MAX));
 reset();
 assert(host(UINT64_MAX)==1&&host(TWATCH_RTC_MIN_EPOCH-1)==1&&clock_now==0&&writes==0);
 assert(host(t)==0&&clock_now==(time_t)t&&marker==t&&stored==1&&writes==3);
 assert(twatch_rtc_read_epoch(&readback)&&readback==t);
 assert(host(t+10)==0&&clock_now==(time_t)t+10&&writes==3&&stored==1);
 assert(host(t+121)==1&&host(t+5)==1&&clock_now==(time_t)t+10&&writes==3);
 assert(optional(t+121)==0&&optional(t+5)==0&&clock_now==(time_t)t+10&&writes==3&&stored==1);
 assert(optional(UINT64_MAX)==1&&optional(TWATCH_RTC_MIN_EPOCH-1)==1&&clock_now==(time_t)t+10);
 assert(host(t+12)==0&&host(t+120)==0&&host(t+121)==1&&writes==3);
 assert(host(t-1)==1&&marker==t);
 clock_now=0;assert(twatch_rtc_restore()&&clock_now==(time_t)t);
 // RTC invalid with a running system clock: remote correction fails closed.
 regs[0][2]|=0x80;assert(host(t+5)==1&&clock_now==(time_t)t);
 clock_now=0;assert(!twatch_rtc_restore()&&host(t-1)==1&&host(t+10000)==0);
 assert(marker==t+10000&&stored==2);
 // Local correction may lower the marker, but not on an invalid RTC write.
 assert(twatch_time_apply(t,true)&&marker==t&&clock_now==(time_t)t);
 fail_calendar=true;
 assert(!twatch_time_apply(t+20,true)&&marker==t&&clock_now==(time_t)t);
 assert(regs[0][0]&0x20);assert(!twatch_rtc_read_epoch(&readback));
 reset();fail_storage=true;assert(host(t)==2&&clock_now==0&&marker==0&&!twatch_rtc_restore());
 reset();assert(host(t)==0);fail_storage=true;assert(!twatch_time_apply(t+20,true));
 assert(marker==t&&clock_now==(time_t)t&&!twatch_rtc_read_epoch(&readback));
 reset();bus_ok=false;assert(host(t)==2&&clock_now==0);
 assert(!twatch_time_apply(UINT64_MAX,true));
 reset();assert(twatch_time_apply(TWATCH_RTC_MAX_EPOCH,true));
 assert(twatch_rtc_read_epoch(&readback)&&readback==TWATCH_RTC_MAX_EPOCH);
 assert(!twatch_motion_detected_hardware());
 puts("V6 RTC/RPC: range, no remote ratchet, readback, failure and local correction PASS");
}
'''
    compile_run(source, MAIN)


if __name__ == '__main__':
    graphics()
    time_policy()
