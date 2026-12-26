"""Tests exact visible address order and highlights (host C compiler required)."""
from pathlib import Path
import tempfile
import subprocess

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


def address_renderers():
    source = (MAIN / "ui/confirm_address.c").read_text()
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
{ (void)d; assert(n==2 || n==3 || n==4 || n==6); return &dummy; }
static void gui_set_parent(gui_view_node_t* n, gui_view_node_t* p) { (void)n;(void)p; }
static void gui_set_padding(gui_view_node_t* p,int kind,int a,int b,int c,int d)
{ (void)p;(void)kind;(void)a;(void)b;(void)c;(void)d; }
static void gui_make_text_font(gui_view_node_t** p,const char* s,color_t col,int font)
{ assert(strlen(s)==1 && font==UBUNTU16_FONT && pos<192); displayed[pos]=*s;colors[pos++]=col;*p=&dummy; }
static void gui_set_align(gui_view_node_t* p,int a,int b) { (void)p;(void)a;(void)b; }
'''
    tests = r'''
int main(void) {
    const char alphabet[]="0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz";
    char address[193];
    btn_data_t buttons[2]={{0},{0}};
    for(size_t n=1;n<=192;++n) {
        for(size_t i=0;i<n;++i) address[i]=alphabet[i%(sizeof(alphabet)-1)];
        address[n]=0;pos=0;
        make_highlighted_address_page("Verify Address",buttons,address,0,n);
        assert(pos==(n>96?96:n));
        if(n>96) make_highlighted_address_page("Verify Address",buttons,address,96,n);
        assert(pos==n && memcmp(address,displayed,n)==0);
        for(size_t i=0;i<n;++i) assert(colors[i]==(i<8 || i+6>=n?0x5F76:TFT_WHITE));
    }
    puts("PASS: all 192 address lengths and exact highlights on both pages");
}
'''
    renderer = fn(source, "static bool address_highlighted") + "\n" + fn(source, "static gui_activity_t* make_highlighted_address_page")
    # Compile both the ordinary grid and 240x240 board path.
    for flags in ("#define ADDRESS_STRING_GRID 1\n", "#define ADDRESS_STRING_GRID 0\n#define CONFIG_BOARD_TYPE_TTGO_TWATCHS3 1\n"):
        compile_run(flags + harness + renderer + "\n" + tests)


if __name__ == "__main__":
    address_renderers()
