"""Compile the actual S3 Pro carousel model, renderer and gesture capture with host stubs."""
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
GUI = (ROOT / 'main/gui.c').read_text()
DASHBOARD = (ROOT / 'main/process/dashboard.c').read_text()


def function(source, start):
    p = source.index(start)
    return source[p:source.index('\n}', p) + 2]


def run():
    # Compile actual code; the stub display verifies the widget cannot draw outside its window.
    source = r'''
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
typedef uint16_t color_t;
typedef struct { uint16_t x1,y1,x2,y2; } dispWin_t;
typedef struct { void* selectables; } gui_activity_t;
typedef struct { bool is_first_render; dispWin_t padded_constraints; } gui_view_node_t;
static gui_activity_t* current_activity;
static color_t _fg;
static const color_t GUI_BLOCKSTREAM_UNHIGHTLIGHTED_DEFAULT=0x494a;
#ifndef FLUID_TEST_NO_FRAMEBUFFER
#define CONFIG_DISPLAY_FULL_FRAME_BUFFER 1
#endif
#define CONFIG_DISPLAY_WIDTH 480
#define CONFIG_DISPLAY_HEIGHT 222
#ifdef CONFIG_DISPLAY_FULL_FRAME_BUFFER
static const dispWin_t GUI_DISPLAY_WINDOW = {0, 0, CONFIG_DISPLAY_WIDTH, CONFIG_DISPLAY_HEIGHT};
#endif
static color_t fb_store[CONFIG_DISPLAY_WIDTH * CONFIG_DISPLAY_HEIGHT + 2];
static color_t* display_hw_get_buffer(void) { return fb_store + 1; }
#define CANARY 0x5aa5
#define TFT_BLACK 0
#define TFT_WHITE 0xffff
#define TFT_LIGHTGREY 0x18c6
#define TFT_DARKGREY 0xef7b
#define DEJAVU18_FONT 1
#define UBUNTU16_FONT 2
#define JADE_ASSERT assert
#define JADE_SEMAPHORE_TAKE(x) ((void)0)
#define JADE_SEMAPHORE_GIVE(x) ((void)0)
#define portTICK_PERIOD_MS 1
static unsigned now;
static unsigned xTaskGetTickCount(void) { return now; }
static unsigned num_rects, num_text;
static dispWin_t allowed = {0, 49, 480, 175};
static void display_fill_rect(int x,int y,int w,int h,color_t c) {
    assert(w>0 && h>0); assert(x>=allowed.x1 && y>=allowed.y1);
    assert(x+w<=allowed.x2 && y+h<=allowed.y2); ++num_rects;
    for(int row=y;row<y+h;row++) for(int col=x;col<x+w;col++) display_hw_get_buffer()[row*CONFIG_DISPLAY_WIDTH+col]=c;
}
static void display_set_font(int f) { assert(f==1 || f==2); }
static int display_get_string_width(const char* label) { assert(label); return (int)strlen(label)*9; }
static void display_print_in_area(const char* label, int x, int y, const dispWin_t* a, bool wrap) {
    (void)label; (void)x; (void)y; (void)wrap;
    assert(a->x1>=allowed.x1 && a->x2<=allowed.x2);
    assert(a->y1>=allowed.y1 && a->y2<=allowed.y2); assert(a->x2>a->x1 && a->y2>a->y1); ++num_text;
}
static color_t test_theme=0x4c04;
static color_t gui_get_highlight_color(void) { return test_theme; }
#include "s3pro_fluid_gui.inc"
static struct { bool is_pressed, fluid_home_press, is_done; } touch_press;
typedef __typeof__(touch_press) touch_press_t;
'''
    source += function(GUI, 'static bool fluid_touch(') + '\n'
    source += r'''
static void check_canary(void) {
    assert(fb_store[0]==CANARY && fb_store[sizeof(fb_store)/sizeof(fb_store[0])-1]==CANARY);
    for(int row=0; row<CONFIG_DISPLAY_HEIGHT; ++row) {
        for(int col=0;col<CONFIG_DISPLAY_WIDTH;++col) {
            if(row>=allowed.y1 && row<allowed.y2 && col>=allowed.x1 && col<allowed.x2) continue;
            assert(display_hw_get_buffer()[row*CONFIG_DISPLAY_WIDTH+col]==CANARY);
        }
    }
}
static void save_preview(const char* name) {
    const char* dir=getenv("S3PRO_FLUID_PREVIEW_DIR"); if(!dir) return;
    char path[1024]; snprintf(path,sizeof(path),"%s/%s.ppm",dir,name);
    FILE* f=fopen(path,"wb"); assert(f);
    fprintf(f,"P6\n%d %d\n255\n",CONFIG_DISPLAY_WIDTH,allowed.y2-allowed.y1);
    for(int y=allowed.y1;y<allowed.y2;++y) for(int x=0;x<CONFIG_DISPLAY_WIDTH;++x) {
        uint16_t v=fluid_swap565(display_hw_get_buffer()[y*CONFIG_DISPLAY_WIDTH+x]);
        const unsigned char rgb[]={ (unsigned char)((v>>11)*255/31), (unsigned char)(((v>>5)&63)*255/63), (unsigned char)((v&31)*255/31) };
        fwrite(rgb,1,3,f);
    }
    fclose(f);
}
static void settle(void) {
    for(int i=0;i<80;i++) fluid_update();
    assert(s3pro_fluid_settled(&fluid));
    assert(fluid.pos>=0 && fluid.pos<S3PRO_FLUID_CYCLE);
    check_canary();
}
static void sample(int x,int y,bool pressed,bool woke,unsigned ms) {
    now=ms; assert(fluid_touch(x,y,pressed,woke)); fluid_update(); check_canary();
}
int main(void) {
    for(size_t i=0;i<sizeof(fb_store)/sizeof(fb_store[0]);++i) fb_store[i]=CANARY;
    gui_activity_t home={0}, other={0};
    gui_view_node_t area={.padded_constraints=allowed};
    const char* labels[5]={"Set Up Jade","Scan SeedQR","Options","Security","microSD"};
    gui_s3pro_fluid_register(&home,&area);
    gui_s3pro_fluid_set_labels(labels);
    current_activity=&home; fluid_activity_changed(); assert(fluid_update());
    assert(num_rects>0 && num_text==0); assert(gui_s3pro_fluid_open(false)==0);
    check_canary();
    // Real palette and anti-alias color-channel regression tests.
    assert(fluid_mix(0x4c04,0xffff,0)==0x4c04);
    assert(fluid_mix(0x4c04,0xffff,255)==0xffff);
    assert(fluid_mix(0,0xffff,128)==0x1084);
    assert(fluid_find_label("Set Up Jade") && fluid_find_label("Scan QR") && fluid_find_label("Ready"));
    assert(!fluid_find_label("unknown"));
    unsigned partial=0;
    for(unsigned y=0;y<64;y++) for(unsigned x=0;x<64;x++) {
        unsigned v=fluid_mask_sample(&fluid_icon_masks[3],x,y); assert(v<=15); if(v>0&&v<15) ++partial;
    }
    assert(partial>40);
    save_preview("setup-jade-green");
    // Capture every card and original Jade theme; clipping canaries are checked during the animations.
    const color_t themes[]={0x4c04,0xe0d3,0xd318,0xa210,0xb294};
    const char* names[]={"setup-jade-green","scan-bitcoin-orange","options-liquid-blue","security-cypherpunk-black","microsd-open-source-opal"};
    for(int i=0;i<5;i++) {
        test_theme=themes[i]; fluid_dirty=true;
        if(i) gui_s3pro_fluid_move(1);
        settle(); save_preview(names[i]);
    }
    test_theme=themes[0]; gui_s3pro_fluid_set_labels(labels); fluid_update();
    const char* green_names[]={"setup-jade-green","scan-jade-green","options-jade-green","security-jade-green","microsd-jade-green"};
    for(int i=1;i<5;i++) { gui_s3pro_fluid_move(1); settle(); save_preview(green_names[i]); }
    const char* locked_labels[5]={"Ready","QR Mode","Options","Security","microSD"};
    const char* active_labels[5]={"Session","Scan QR","Options","Security","microSD"};
    gui_s3pro_fluid_set_labels(locked_labels); fluid_update(); check_canary();
    gui_s3pro_fluid_move(1); settle();
    gui_s3pro_fluid_set_labels(active_labels); fluid_update(); check_canary();
    gui_s3pro_fluid_move(1); settle();
    gui_s3pro_fluid_set_labels(labels); fluid_update();
    // Wrap repeated physical navigation both ways; don't open unsettled frames.
    for(int i=1;i<=21;i++) {
        gui_s3pro_fluid_move(1); assert(gui_s3pro_fluid_open(false)==-1); settle();
        assert(gui_s3pro_fluid_open(false)==i%5);
    }
    for(int i=20;i>=0;i--) {
        gui_s3pro_fluid_move(-1); settle(); assert(gui_s3pro_fluid_open(false)==i%5);
    }
    // Center tap generates precisely one pending index, not a GUI button event.
    sample(240,100,true,false,0); sample(240,100,false,false,80);
    assert(gui_s3pro_fluid_open(true)==0); assert(gui_s3pro_fluid_open(true)==-1);
    // Wake-only tap cannot open or move.
    sample(240,100,true,true,100); sample(240,100,false,false,180);
    assert(gui_s3pro_fluid_open(true)==-1); assert(gui_s3pro_fluid_open(false)==0);
    // Side tap moves one place; never opens.
    sample(430,100,true,false,200); sample(430,100,false,false,250); settle();
    assert(gui_s3pro_fluid_open(true)==-1); assert(gui_s3pro_fluid_open(false)==1);
    // Drag follows the finger before release; then snaps and wraps naturally.
    sample(350,100,true,false,300); sample(200,100,true,false,500);
    assert(fluid.pos>fluid.start_pos); sample(120,100,true,false,700);
    sample(120,100,false,false,900); settle(); assert(gui_s3pro_fluid_open(false)==2);
    assert(gui_s3pro_fluid_open(true)==-1);
    // Reverse drag over the seam.
    gui_s3pro_fluid_set_labels(labels); fluid_update();
    sample(100,100,true,false,1000); sample(330,100,true,false,1300);
    sample(330,100,false,false,1500); settle(); assert(gui_s3pro_fluid_open(false)==4);
    // Fast flick adds at most one extra tile; never opens a menu.
    sample(400,100,true,false,1600); sample(170,100,true,false,1650);
    sample(170,100,false,false,1670); settle(); assert(gui_s3pro_fluid_open(false)==1);
    // Vertical drag and leaving the area cannot click.
    sample(240,60,true,false,1700); sample(240,140,true,false,1750);
    sample(240,140,false,false,1800); settle(); assert(gui_s3pro_fluid_open(true)==-1);
    sample(240,100,true,false,1900); sample(240,200,true,false,1950);
    sample(240,100,false,false,2000); settle(); assert(gui_s3pro_fluid_open(true)==-1);
    // Switch to another activity during a press and back before release;
    // the captured press is still consumed and cannot open either screen.
    sample(240,100,true,false,2100); current_activity=&other; fluid_activity_changed();
    assert(!fluid_update()); assert(gui_s3pro_fluid_open(false)==-1);
    current_activity=&home; fluid_activity_changed();
    sample(240,100,false,false,2200); assert(gui_s3pro_fluid_open(true)==-1);
    // A completed tap is discarded on any intervening activity change.
    sample(240,100,true,false,2300); sample(240,100,false,false,2400);
    current_activity=&other; fluid_activity_changed(); current_activity=&home; fluid_activity_changed();
    assert(gui_s3pro_fluid_open(true)==-1);
    // A user touching a moving card brakes but cannot open it.
    gui_s3pro_fluid_move(1); fluid_update(); sample(240,100,true,false,2500);
    sample(240,100,false,false,2550); settle(); assert(gui_s3pro_fluid_open(true)==-1);
    // Also clip against a narrower activity to exercise horizontal guard pixels.
    for(size_t i=0;i<sizeof(fb_store)/sizeof(fb_store[0]);++i) fb_store[i]=CANARY;
    allowed.x1=20; allowed.x2=460; area.padded_constraints=allowed; fluid_dirty=true;
    fluid_update(); check_canary();
    puts("Fluid carousel HD assets, RGB565 mixing, framebuffer canaries, wrap and input isolation: PASS");
    return 0;
}
'''
    with tempfile.TemporaryDirectory() as td:
        td = Path(td)
        (td / 'test.c').write_text(source)
        subprocess.run(['cc', '-std=gnu99', '-Wall', '-Wextra', '-Werror', '-fsanitize=undefined', '-I', str(ROOT/'main'), str(td/'test.c'), '-o', str(td/'test')], check=True)
        subprocess.run([str(td/'test')], check=True)
        # Also compile and run the non-framebuffer fallback, without replacing buffered previews.
        import os
        env = os.environ.copy()
        env.pop('S3PRO_FLUID_PREVIEW_DIR', None)
        subprocess.run(['cc', '-std=gnu99', '-Wall', '-Wextra', '-Werror', '-fsanitize=undefined', '-DFLUID_TEST_NO_FRAMEBUFFER', '-I', str(ROOT/'main'), str(td/'test.c'), '-o', str(td/'fallback')], check=True)
        subprocess.run([str(td/'fallback')], check=True, env=env)
    assert 'esp_event_post' not in function(GUI, 'static bool fluid_touch(')
    assert 'select_action' not in function(GUI, 'static bool fluid_touch(')
    assert DASHBOARD.count('.text = "Security", .btn_id = BTN_S3PRO_SECURITY_CENTER') == 3
    assert DASHBOARD.count('.text = "microSD", .btn_id = BTN_SETTINGS_USBSTORAGE') == 3
    assert 'handle_settings_from(false, true)' in DASHBOARD
    assert 'if (!acted && !show_connect_screen) { acted = handle_fluid_selection(true); }' in DASHBOARD


if __name__ == '__main__':
    run()
