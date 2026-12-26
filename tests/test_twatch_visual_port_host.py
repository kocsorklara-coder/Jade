"""Host tests for the T-Watch visual port (requires a C compiler)."""
from pathlib import Path
import tempfile
import subprocess
import re

MAIN = Path(__file__).resolve().parents[1] / "main"


def fn(source, name):
    start = source.index(name)
    return source[start:source.index("\n}", start) + 2]


def compile_run(source):
    with tempfile.TemporaryDirectory() as tmp:
        path = Path(tmp)
        (path / "test.c").write_text(source)
        subprocess.run(["cc", "-std=c11", "-Wall", "-Wextra", "-Werror",
                        "-fsanitize=undefined", str(path / "test.c"), "-o", str(path / "test")], check=True)
        subprocess.run([str(path / "test")], check=True)


def address_and_colors():
    source = (MAIN / "ui/confirm_address.c").read_text()
    gui = (MAIN / "gui.c").read_text()
    fluid = (MAIN / "twatch_fluid_gui.inc").read_text()
    harness = r'''
#include <assert.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#define JADE_ASSERT assert
#define MAX_DISPLAY_ADDRESS_LEN 96
#define UI_COLUMN 0
#define UI_ROW 1
#define GUI_SPLIT_RELATIVE 0
#define GUI_MARGIN_ALL_DIFFERENT 0
#define GUI_ALIGN_CENTER 0
#define GUI_ALIGN_MIDDLE 0
#define UBUNTU16_FONT 3
#define TFT_WHITE 0xffff
#define TFT_RED 0x00f8
typedef uint16_t color_t;
typedef struct { int unused; } gui_view_node_t;
typedef struct { gui_view_node_t* root_node; } gui_activity_t;
typedef struct { int unused; } btn_data_t;
static gui_view_node_t dummy;
static gui_activity_t activity = {&dummy};
static char displayed[193];
static color_t colors[193];
static size_t pos;
static gui_activity_t* gui_make_activity(void) { return &activity; }
static gui_view_node_t* add_title_bar(gui_activity_t* a, const char* t, btn_data_t* b, int n, void* v)
{ (void)a;(void)t;(void)b; (void)n;(void)v; return &dummy; }
static gui_view_node_t* make_even_split(int d, int n)
{ (void)d; assert(n==2 || n==4); return &dummy; }
static void gui_set_parent(gui_view_node_t* n, gui_view_node_t* p) { (void)n;(void)p; }
static void gui_make_hsplit(gui_view_node_t** p,int k,int n,int a,int b,int c)
{ (void)k; assert(n==3 && a+b+c==100); *p=&dummy; }
static void gui_set_padding(gui_view_node_t* p,int kind,int a,int b,int c,int d)
{ (void)p;(void)kind;(void)a;(void)b;(void)c;(void)d; }
static void gui_make_text_font(gui_view_node_t** p,const char* s,color_t col,int font)
{ assert(strlen(s)==1 && font==UBUNTU16_FONT && pos<192); displayed[pos]=*s;colors[pos++]=col;*p=&dummy; }
static void gui_set_align(gui_view_node_t* p,int a,int b) { (void)p;(void)a;(void)b; }
'''
    tests = r'''
static unsigned reference(int x,int y,int radius) {
    const int r=radius*8;
    unsigned covered=0;
    for(int sy=1;sy<8;sy+=2) for(int sx=1;sx<8;sx+=2) {
        const int dx=r-x*8-sx, dy=r-y*8-sy;
        if(dx*dx+dy*dy<=r*r) ++covered;
    }
    return (covered*255+8)/16;
}
int main(void) {
    const char alphabet[]="0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz";
    char address[193];
    btn_data_t buttons[2]={{0},{0}};
    for(size_t n=1;n<=192;++n) {
        for(size_t i=0;i<n;++i) address[i]=alphabet[i%(sizeof(alphabet)-1)];
        address[n]=0;pos=0;
        make_twatch_address_page("Verify Address",buttons,address,0,n);
        assert(pos==(n>96?96:n));
        if(n>96) make_twatch_address_page("Verify Address",buttons,address,96,n);
        assert(pos==n && memcmp(address,displayed,n)==0);
        for(size_t i=0;i<n;++i) assert(colors[i]==(i<8 || i+6>=n?0x5F76:TFT_WHITE));
    }
    for(int r=1;r<=16;++r) for(int y=0;y<r;++y) for(int x=0;x<r;++x)
        assert(twfluid_corner_alpha(x,y,r)==reference(x,y,r));
    char glyph[2];color_t color;
    twatch_ble_status_icon(false,true,glyph,&color);assert(glyph[0]=='F'&&color==TFT_RED);
    twatch_ble_status_icon(false,false,glyph,&color);assert(glyph[0]=='F'&&color==TFT_RED);
    twatch_ble_status_icon(true,false,glyph,&color);assert(glyph[0]=='E'&&color==TFT_WHITE);
    twatch_ble_status_icon(true,true,glyph,&color);assert(glyph[0]=='Q'&&color==0x1F06);
    puts("PASS: all 192 address lengths, exact highlights, equivalent AA, BLE visual states");
}
'''
    compile_run(harness + fn(source, "static bool twatch_address_blue") + "\n"
                + fn(source, "static gui_activity_t* make_twatch_address_page") + "\n"
                + fn(fluid, "static unsigned twfluid_corner_alpha") + "\n"
                + fn(gui, "static void twatch_ble_status_icon") + "\n" + tests)


def startup():
    data = (MAIN / "twatch_startup_art.h").read_text()
    assert len(re.findall(r"0x[0-9a-f]{4}", data)) == 224 * 113
    gui = (MAIN / "gui.c").read_text()
    assert "pic->width = 224;" in gui and "pic->height = 113;" in gui
    assert "memcpy(pic->data, twatch_startup_pixels, sizeof(twatch_startup_pixels));" in gui
    print("PASS: startup asset pixel count and renderer dimensions")


if __name__ == "__main__":
    address_and_colors()
    startup()
