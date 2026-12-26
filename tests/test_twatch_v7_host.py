"""Compile the actual T-Watch PIN model/touch and BLE pairing branches with host stubs."""
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
MAIN = ROOT / 'main'


def fn(source, name):
    start = source.index(name)
    return source[start:source.index('\n}', start) + 2]


def compile_run(source):
    with tempfile.TemporaryDirectory() as tmp:
        tmp = Path(tmp)
        (tmp/'test.c').write_text(source)
        subprocess.run(['cc','-std=gnu11','-O1','-g','-Wall','-Wextra','-Werror',
                        '-fsanitize=undefined',str(tmp/'test.c'),'-o',str(tmp/'test')],check=True)
        subprocess.run([str(tmp/'test')],check=True)


def pin_model():
    src = (MAIN/'ui/digit_entry.c').read_text()
    ui = (MAIN/'ui.h').read_text()
    data = ui[ui.index('#define DIGIT_ENTRY_SIZE'):ui.index('} digit_entry_t;')+len('} digit_entry_t;')]
    pre = r'''
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <stdarg.h>
#define CONFIG_BOARD_TYPE_TTGO_TWATCHS3 1
#define CONFIG_DISPLAY_TOUCH_DIRECT 1
#define CONFIG_DISPLAY_WIDTH 240
#define CONFIG_DISPLAY_HEIGHT 240
#define JADE_ASSERT assert
typedef struct { char text[64]; } gui_view_node_t;
typedef struct { gui_view_node_t* root_node; bool pin_mode; } gui_activity_t;
typedef int wait_event_data_t;
typedef uint16_t color_t;
#define TFT_BLACK 0
#define TFT_WHITE 0xffff
#define TFT_LIGHTGREY 0x1234
#define GUI_BLOCKSTREAM_BUTTONBORDER_GREY 123
#define GUI_DEFAULT_FONT 1
#define GUI_TITLE_FONT 2
#define DEJAVU24_FONT 3
#define TWATCH_CLOCK_FONT 4
#define JADE_SYMBOLS_16x16_FONT 5
#define GUI_ALIGN_CENTER 1
#define GUI_ALIGN_MIDDLE 2
#define GUI_MARGIN_ALL_DIFFERENT 3
#define GUI_BORDER_ALL 4
#define GUI_SPLIT_RELATIVE 5
#define GUI_SPLIT_ABSOLUTE 6
#define FILL_PLAIN 7
#define GUI_BUTTON_EVENT "btn"
#define GUI_EVENT "gui"
#define ESP_EVENT_ANY_ID -1
#define ESP_OK 0
#define BTN_EVENT_TIMEOUT 0
#define BTN_TWATCH_PIN_MINUS 1
#define BTN_TWATCH_PIN_PLUS 2
#define BTN_TWATCH_PIN_BACK 3
#define BTN_TWATCH_PIN_NEXT 4
#define GUI_WHEEL_LEFT_EVENT 10
#define GUI_WHEEL_RIGHT_EVENT 11
typedef struct { const char* txt; unsigned font; unsigned ev_id; gui_view_node_t *btn,*content; } btn_data_t;
static gui_view_node_t nodes[500]; static unsigned allocated,random_calls,arms,registrations;
static gui_activity_t act;
static int scripted[64]; static unsigned pos,len;
static uint8_t get_uniform_random_byte(uint8_t n){assert(n==10);return (uint8_t)((++random_calls*7)%n);}
static color_t gui_get_highlight_color(void){return 123;}
static gui_view_node_t* alloc(void){assert(allocated<500);return &nodes[allocated++];}
static gui_activity_t* gui_make_activity(void){act=(gui_activity_t){.root_node=alloc()};return &act;}
static void gui_update_text(gui_view_node_t*n,const char*s){assert(n&&s);snprintf(n->text,sizeof(n->text),"%s",s);}
static void gui_make_text_font(gui_view_node_t**n,const char*s,color_t c,uint32_t f){(void)c;(void)f;*n=alloc();gui_update_text(*n,s);}
static void gui_make_text(gui_view_node_t**n,const char*s,color_t c){gui_make_text_font(n,s,c,1);}
static void gui_set_align(gui_view_node_t*n,int a,int b){assert(n);(void)a;(void)b;}
static void gui_set_parent(gui_view_node_t*n,gui_view_node_t*p){assert(n&&p);}
static void gui_set_margins(gui_view_node_t*n,int s,...){assert(n);(void)s;}
static void gui_set_padding(gui_view_node_t*n,int s,...){assert(n);(void)s;}
static void gui_set_color(gui_view_node_t*n,color_t c){assert(n);(void)c;}
static void gui_set_borders(gui_view_node_t*n,color_t c,int s,int b){assert(n);(void)c;(void)s;(void)b;}
static void gui_repaint(gui_view_node_t*n){assert(n);}
static void gui_make_fill(gui_view_node_t**n,color_t c,int kind,gui_view_node_t*p){*n=alloc();(void)c;(void)kind;(void)p;}
static void gui_make_vsplit(gui_view_node_t**n,int kind,int parts,...){*n=alloc();(void)kind;(void)parts;}
static void gui_make_hsplit(gui_view_node_t**n,int kind,int parts,...){*n=alloc();(void)kind;(void)parts;}
static void add_button(gui_view_node_t*p,btn_data_t*b){assert(p);b->btn=alloc();assert(b->txt||b->content);}
static void gui_set_activity_initial_selection(gui_view_node_t*n){assert(n);}
static gui_view_node_t* add_title_bar(gui_activity_t*a,const char*t,void*b,int cnt,gui_view_node_t**title){assert(a&&t);(void)b;(void)cnt;*title=alloc();return alloc();}
static void gui_twatch_vertical_nav(gui_activity_t*a,gui_view_node_t*n){assert(a&&n);}
static void gui_twatch_pin_enable(gui_activity_t*a){a->pin_mode=true;}
static void gui_twatch_pin_arm(gui_activity_t*a){assert(a->pin_mode);++arms;}
static bool idletimer_register_activity(bool b){return !b;}
static wait_event_data_t* gui_activity_make_wait_event_data(gui_activity_t*a){static int data;assert(a);return &data;}
static void sync_wait_event_handler(void) {}
static void gui_activity_register_event(gui_activity_t*a,const char*b,int c,void(*handler)(void),wait_event_data_t*d){assert(a&&b&&handler&&d&&c==-1);++registrations;}
static int sync_wait_event(wait_event_data_t*d,void*a,int32_t*event,void*b,int timeout){assert(d&&pos<len&&!timeout);(void)a;(void)b;*event=scripted[pos++];return ESP_OK;}
static bool gui_activity_wait_event(gui_activity_t*a,const char*b,int c,void*d,int32_t*event,void*e,int t){(void)a;(void)b;(void)c;(void)d;(void)e;(void)t;*event=GUI_WHEEL_RIGHT_EVENT;return true;}
static int gui_get_click_event(void){return 12;}
'''
    code = src[src.index('#define CHAR_BACKSPACE'):src.rindex('#endif // AMALGAMATED_BUILD')]
    test = r'''
int main(void) {
 digit_entry_t e={.entry_type=DIGIT_ENTRY_PIN,.initial_state=RANDOM,.digits_shown=false};
 make_digit_entry_activity(&e,"Enter PIN",NULL);
 assert(act.pin_mode && e.current_selected_value==7 && random_calls==1);
 assert(!strcmp(e.twatch_pin_progress->text,"_ _ _ _ _ _"));
 assert(!strcmp(e.twatch_pin_back_label->text,"Cancel"));
 e.current_selected_value=9; step_current_digit_entry_value(&e,1);
 assert(e.current_selected_value==0);
 step_current_digit_entry_value(&e,-1); assert(e.current_selected_value==9);
 assert(!digit_entry_value_allowed(&e,10)&&!digit_entry_value_allowed(&e,11));
 for(unsigned i=0;i<5;i++){
   e.current_selected_value=(uint8_t)(i+1);assert(next_selected_digit(&e));
   assert(e.digit[i]==i+1 && e.twatch_pin_progress->text[2*i]=='*');
 }
 assert(!strcmp(e.twatch_pin_next_label->text,"Done")&&!strcmp(e.twatch_pin_back_label->text,"Back"));
 assert(!strpbrk(e.twatch_pin_progress->text,"0123456789"));
 assert(prev_selected_digit(&e)&&e.selected_digit==4&&e.digit[4]==0xff);
 assert(!strcmp(e.twatch_pin_next_label->text,"Next"));
 reset_digit_entry(&e,"Repeat PIN");
 assert(e.selected_digit==0&&!strcmp(e.twatch_pin_progress->text,"_ _ _ _ _ _"));
 for(unsigned i=0;i<6;i++)assert(e.digit[i]==0xff);
 len=7;pos=0;scripted[0]=999;for(unsigned i=1;i<7;i++)scripted[i]=BTN_TWATCH_PIN_NEXT;
 assert(run_digit_entry_loop(&e)&&e.selected_digit==6 && registrations==1 && arms==7);
 assert(!strcmp(e.twatch_pin_progress->text,"* * * * * *")&&!strcmp(e.twatch_pin_value->text,"-"));
 reset_digit_entry(&e,NULL);len=1;pos=0;scripted[0]=BTN_TWATCH_PIN_BACK;
 assert(!run_digit_entry_loop(&e)&&registrations==1);
 // Original non-secret challenge and variable-length numeric index keep their backspace/enter behavior.
 digit_entry_t challenge={.entry_type=DIGIT_ENTRY_PIN,.initial_state=RANDOM,.digits_shown=true};
 assert(!twatch_secret_pin(&challenge)&&digit_entry_value_allowed(&challenge,10));
 digit_entry_t index={.entry_type=DIGIT_ENTRY_INDEX,.initial_state=ZERO,.digits_shown=true};
 assert(digit_entry_value_allowed(&index,10)&&digit_entry_value_allowed(&index,11));
 puts("V7 PIN: randomized selector, masking, six digits, back, cancel, repeat, separate events PASS");
}
'''
    compile_run(pre+data+'\n'+code+test)


def pin_touch():
    src = (MAIN/'gui.c').read_text()
    pre = r'''
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stddef.h>
#define CONFIG_BOARD_TYPE_TTGO_TWATCHS3 1
#define CONFIG_DISPLAY_TOUCH_DIRECT 1
#define GUI_BUTTON_EVENT 1
#define GUI_EVENT 2
#define GUI_FRONT_CLICK_EVENT 3
#define GUI_BUTTON_EVENT_NONE (-2)
#define BTN_TWATCH_PIN_MINUS 10
#define BTN_TWATCH_PIN_PLUS 11
#define BTN_TWATCH_PIN_BACK 12
#define BTN_TWATCH_PIN_NEXT 13
#define ESP_OK 0
typedef struct view_node_button_data { int32_t click_event_id; bool is_critical; void* args; } data_t;
typedef struct gui_activity_t gui_activity_t;
typedef struct gui_view_node_t { gui_activity_t* activity; bool is_active,is_selected; data_t data; } gui_view_node_t;
typedef struct { gui_view_node_t* node; } selectable_t;
struct gui_activity_t { selectable_t* selectables; bool twatch_pin_mode,twatch_pin_armed,twatch_pin_arm_pending; };
static gui_activity_t* current_activity;
static const int gui_click_event=GUI_FRONT_CLICK_EVENT;
typedef int esp_err_t;
static unsigned btn,raw,confirm;
static bool full;
static data_t* node_get_button_data(gui_view_node_t*n){return &n->data;}
static esp_err_t esp_event_post(int base,int32_t id,const void*arg,size_t size,int wait){
 (void)id;(void)arg;(void)size;(void)wait;if(full)return -1;if(base==GUI_BUTTON_EVENT)++btn;else ++raw;return ESP_OK;
}
static void twatch_haptic_confirm(void){++confirm;}
'''
    test = r'''
int main(void) {
 gui_activity_t a={.twatch_pin_mode=true,.twatch_pin_armed=true},other={0};
 gui_view_node_t n={.activity=&a,.is_active=true,.is_selected=true,.data={.click_event_id=BTN_TWATCH_PIN_NEXT}};
 selectable_t sel={.node=&n};a.selectables=&sel;current_activity=&a;
 twatch_post_touch_button(&n,false);assert(btn==1&&!raw&&!a.twatch_pin_armed);
 twatch_post_touch_button(&n,false);assert(btn==1);
 a.twatch_pin_armed=true;n.data.click_event_id=999;
 twatch_post_touch_button(&n,false);assert(btn==1&&a.twatch_pin_armed);
 n.data.click_event_id=BTN_TWATCH_PIN_MINUS;
 twatch_post_touch_button(&n,true);assert(btn==1);
 current_activity=&other;twatch_post_touch_button(&n,false);assert(btn==1);
 current_activity=&a;full=true;twatch_post_touch_button(&n,false);
 assert(btn==1&&!a.twatch_pin_armed&&a.twatch_pin_arm_pending);
 full=false;a.twatch_pin_armed=true;n.is_selected=false;
 twatch_post_touch_button(&n,false);assert(btn==1);
 n.is_selected=true;a.twatch_pin_mode=false;n.data.is_critical=true;n.data.click_event_id=99;
 twatch_post_touch_button(&n,false);assert(btn==1&&!raw);
 twatch_post_touch_button(&n,true);assert(btn==2&&confirm==1&&!raw);
 n.data.is_critical=false;twatch_post_touch_button(&n,false);assert(btn==3&&raw==1);
 puts("V7 touch: one PIN event per arm; no generic click, wrong ID, cross-screen or critical bypass PASS");
}
'''
    compile_run(pre+fn(src,'static void twatch_post_touch_button(')+test)


def ble_policy():
    src=(MAIN/'ble/ble.c').read_text()
    branch=src[src.index('    case BLE_GAP_EVENT_REPEAT_PAIRING:'):src.index('\n    }\n\n    return 0;',src.index('    case BLE_GAP_EVENT_REPEAT_PAIRING:'))]
    pre=r'''
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#define CONFIG_BOARD_TYPE_TTGO_TWATCHS3 1
#define CONFIG_DISPLAY_TOUCH_DIRECT 1
#define BLE_GAP_EVENT_REPEAT_PAIRING 1
#define BLE_GAP_EVENT_PASSKEY_ACTION 2
#define BLE_GAP_REPEAT_PAIRING_IGNORE 2
#define BLE_SM_IOACT_NUMCMP 3
#define BLE_SM_IOACT_DISP 4
#define BLE_SM_IOACT_OOB 5
#define BLE_SM_IOACT_INPUT 6
#define BLE_SM_ERR_NUMCMP 12
#define BLE_HS_SM_US_ERR(x) (x)
#define BLE_ERR_REM_USER_CONN_TERM 19
#define TWATCH_BLE_CONFIRM_TIMEOUT_MS 25000
#define JADE_LOGI(...) ((void)0)
#define JADE_LOGW(...) ((void)0)
#define JADE_LOGE(...) ((void)0)
#define JADE_ASSERT assert
#define GUI_BUTTON_EVENT 1
#define ESP_EVENT_ANY_ID (-1)
#define BTN_EVENT_TIMEOUT 0
#define BTN_BLE_CONFIRM 1
#define BTN_BLE_DENY 2
#define ESP_NO_EVENT 1
#define ESP_OK 0
#define pdMS_TO_TICKS(x) (x)
typedef int esp_err_t; typedef unsigned TickType_t;
typedef int gui_activity_t; typedef int wait_event_data_t;
struct ble_gap_conn_desc { int peer_id_addr; };
struct ble_sm_io { int action, numcmp_accept; };
struct ble_gap_event { int type; struct { int conn_handle; struct { int action; uint32_t numcmp; } params; } passkey; };
static bool ble_is_enabled, stealth, switched;
static int approve, injected, accepted, disconnected, shown, registered;
static uint32_t twatch_ble_challenge_serial, current_confirm, current_deny, old_confirm;
static unsigned now;
static gui_activity_t prior,dialog, other;
static gui_activity_t* current;
static int ble_gap_conn_find(int h,struct ble_gap_conn_desc*d){assert(h==7);(void)d;return 0;}
static void ble_print_conn_desc(struct ble_gap_conn_desc*d){(void)d;}
static bool gui_twatch_stealth_gate_active(void){return stealth;}
static int ble_sm_inject_io(int h,struct ble_sm_io*p){assert(h==7);++injected;accepted=p->numcmp_accept;return accepted?0:BLE_SM_ERR_NUMCMP;}
static int ble_gap_terminate(int h,int reason){assert(h==7&&reason==19);++disconnected;return 0;}
static gui_activity_t* gui_current_activity(void){return current;}
static gui_activity_t* twatch_make_ble_confirmation(uint32_t n,uint32_t c,uint32_t d){
 assert(n<=999999&&d==c+1);old_confirm=current_confirm;current_confirm=c;current_deny=d;return &dialog;
}
static wait_event_data_t* gui_activity_make_wait_event_data(gui_activity_t* a){static int data;assert(a==&dialog);return &data;}
static void sync_wait_event_handler(void){}
static void gui_activity_register_event(gui_activity_t*a,int b,int c,void(*h)(void),wait_event_data_t*d){assert(a==&dialog&&b==GUI_BUTTON_EVENT&&((uint32_t)c==current_confirm||(uint32_t)c==current_deny)&&h&&d);++registered;}
static bool idletimer_register_activity(bool b){return !b;}
static void gui_set_current_activity(gui_activity_t*a){if(a==&dialog){assert(registered);++shown;}current=a;}
static unsigned xTaskGetTickCount(void){return now;}
static int sync_wait_event(wait_event_data_t*d,void*b,int32_t*event,void*c,unsigned ticks){
 (void)d;(void)b;(void)c;now+=ticks;
 if(switched){current=&other;*event=(int32_t)current_confirm;return ESP_OK;}
 if(approve){*event=(int32_t)(approve==BTN_BLE_CONFIRM?current_confirm:approve==BTN_BLE_DENY?current_deny:old_confirm);return ESP_OK;}
 return ESP_NO_EVENT;
}
static int handler(struct ble_gap_event*event) {
 struct ble_gap_conn_desc desc;int rc;
 switch(event->type) {
'''
    test=r'''
 }
 return 0;
}
static void reset(void){ble_is_enabled=true;stealth=switched=false;approve=injected=accepted=disconnected=shown=registered=0;now=0;current=&prior;}
int main(void){
 struct ble_gap_event e={.type=BLE_GAP_EVENT_REPEAT_PAIRING};
 reset();assert(handler(&e)==BLE_GAP_REPEAT_PAIRING_IGNORE&&!shown&&!injected&&!disconnected);
 e=(struct ble_gap_event){.type=BLE_GAP_EVENT_PASSKEY_ACTION,.passkey={.conn_handle=7,.params={.action=BLE_SM_IOACT_NUMCMP,.numcmp=123456}}};
 reset();approve=BTN_BLE_CONFIRM;assert(handler(&e)==0&&injected==1&&accepted==1&&shown==1&&!disconnected&&current==&prior);
 reset();approve=BTN_BLE_DENY;assert(handler(&e)==0&&injected==1&&!accepted&&disconnected==1);
 reset();approve=99;assert(handler(&e)==0&&injected==1&&!accepted&&disconnected==1);
 reset();assert(handler(&e)==0&&injected==1&&!accepted&&disconnected==1&&now==25000);
 reset();stealth=true;assert(handler(&e)==0&&!shown&&injected==1&&!accepted);
 reset();switched=true;assert(handler(&e)==0&&injected==1&&!accepted&&current==&other);
 reset();e.passkey.params.numcmp=1000000;assert(handler(&e)==0&&!shown&&injected==1&&!accepted);
 puts("V7 BLE: bond preserved, compare once, explicit deny, timeout, stealth and stale screen rejection PASS");
}
'''
    compile_run(pre+branch+test)


def touch_integration():
    src=(MAIN/'gui.c').read_text()
    a=src.index('static bool twatch_touch_blocked;')
    b=src.index('\n#else\nvoid gui_touch_update',a)
    headers=r'''
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
#include <stdio.h>
#include <assert.h>
#include <stdlib.h>
typedef uint32_t TickType_t;
typedef int SemaphoreHandle_t;
#define pdTRUE 1
#define ESP_OK 0
typedef int esp_err_t;
static void twatch_haptic_confirm(void){}
static void twatch_haptic_click(void){}
#define pdMS_TO_TICKS(x) (x)
#define pdTICKS_TO_MS(x) (x)
#define TWATCH_APPROVAL_HOLD_MS 3000
#define TWATCH_APPROVAL_SAMPLE_MS 250
#define GUI_TOUCH_DELTA 15
#define GUI_BUTTON_EVENT 1
#define GUI_EVENT 2
#define GUI_BUTTON_EVENT_NONE 0
#define GUI_FRONT_CLICK_EVENT 1
#define BTN_TWATCH_PIN_MINUS 10
#define BTN_TWATCH_PIN_PLUS 11
#define BTN_TWATCH_PIN_BACK 12
#define BTN_TWATCH_PIN_NEXT 13
#define GUI_WHEEL_LEFT_EVENT 2
#define GUI_WHEEL_RIGHT_EVENT 3
#define CONFIG_DISPLAY_WIDTH 240
typedef struct gui_activity gui_activity_t;
typedef struct gui_view_node gui_view_node_t;
typedef struct selectable selectable_t;
struct view_node_button_data { int click_event_id; void* args; bool is_critical; };
struct gui_view_node { gui_activity_t* activity; bool is_active, is_selected; struct view_node_button_data data; };
struct selectable { gui_view_node_t* node; selectable_t* next; };
struct gui_activity { selectable_t* selectables; bool twatch_stealth,twatch_nav_vertical,twatch_home_root,twatch_pin_mode,twatch_pin_armed,twatch_pin_arm_pending; gui_view_node_t* root_node; gui_view_node_t* touch_nav_area; gui_view_node_t* twatch_nav_back_area; };
typedef struct { gui_activity_t* activity; gui_view_node_t* node; TickType_t start,last_sample;unsigned generation;
 uint16_t x,y,last_x,last_y; bool is_pressed,is_on_node,has_moved,is_done; } touch_press_t;
static touch_press_t touch_press;
static gui_activity_t* current_activity;
static unsigned twatch_hold_seconds,twatch_activity_generation;
static bool twatch_redraw_requested,gui_orientation_flipped;
static int gui_mutex=1,gui_click_event=GUI_FRONT_CLICK_EVENT;
static bool lock_ok=true,wake=false,queue_full=false;
static unsigned btn_events,raw_events; static TickType_t clock_now;
static TickType_t xTaskGetTickCount(void){return clock_now;}
static int xSemaphoreTake(int mutex, unsigned wait){(void)mutex;(void)wait;return lock_ok;}
static void xSemaphoreGive(int mutex){(void)mutex;}
static bool idletimer_register_activity(bool ui){(void)ui;bool r=wake;wake=false;return r;}
static gui_view_node_t root_node;
static bool is_point_in_node(const gui_view_node_t* n,unsigned x,unsigned y){return n==&root_node ? x<240&&y>=20&&y<240 : x>=10&&x<=100&&y>=10&&y<=100;}
static gui_view_node_t* find_node_at_point(gui_activity_t* a,unsigned x,unsigned y){return a&&a->selectables&&a->selectables->node->is_active&&is_point_in_node(a->selectables->node,x,y)?a->selectables->node:NULL;}
static void set_tree_selection(gui_view_node_t* n,bool selected){n->is_selected=selected;}
static struct view_node_button_data* node_get_button_data(gui_view_node_t* n){return &n->data;}
static int esp_event_post(int base,int id,const void* args,size_t n,unsigned wait){(void)id;(void)args;(void)n;(void)wait;if(queue_full)return -1;if(base==GUI_BUTTON_EVENT)++btn_events;else ++raw_events;return 0;}
static void touch_nav_tap(gui_activity_t* a,unsigned x,unsigned y){(void)a;(void)x;(void)y;++raw_events;}
'''
    test=r'''
static gui_activity_t act; static gui_view_node_t node; static selectable_t item;
static void setup(bool critical) {
 touch_press=(touch_press_t){0};twatch_touch_blocked=false;twatch_hold_seconds=0;twatch_activity_generation=1;
 btn_events=raw_events=0;clock_now=0; wake=false;lock_ok=true;queue_full=false;
 node=(gui_view_node_t){.activity=&act,.is_active=true,.is_selected=true,.data={.click_event_id=7,.is_critical=critical}};
 item=(selectable_t){.node=&node,.next=&item};act=(gui_activity_t){.selectables=&item};current_activity=&act;
}
static void sample(unsigned t,unsigned x,bool down){clock_now=t;gui_touch_update(x,50,down);}
static void hold(unsigned until){for(unsigned t=0;t<=until;t+=100)sample(t,50,true);}
int main(void){
 setup(true); sample(0,50,true); sample(100,50,false); assert(btn_events==0&&raw_events==0);
 setup(true); hold(2900);assert(btn_events==0&&twatch_hold_seconds==1);sample(3000,50,true);assert(btn_events==1&&raw_events==0);sample(3100,50,true);sample(3200,50,false);assert(btn_events==1);
 setup(true);hold(1000);assert(twatch_hold_seconds==2);sample(1100,70,true);for(unsigned t=1200;t<=3500;t+=100)sample(t,50,true);assert(btn_events==0);sample(3600,50,false);
 setup(true);hold(1000);sample(1500,50,true);for(unsigned t=1600;t<=4500;t+=100)sample(t,50,true);assert(btn_events==0);
 setup(true);hold(1000);gui_touch_cancel();for(unsigned t=1100;t<=4500;t+=100)sample(t,50,true);assert(btn_events==0);sample(4600,50,false);for(unsigned t=4700;t<=7700;t+=100)sample(t,50,true);assert(btn_events==1);
 setup(true);hold(1000);++twatch_activity_generation;for(unsigned t=1100;t<=4500;t+=100)sample(t,50,true);assert(btn_events==0);
 setup(true);wake=true;hold(4000);assert(btn_events==0);sample(4100,50,false);
 setup(true);hold(1000);node.is_active=false;for(unsigned t=1100;t<=4500;t+=100)sample(t,50,true);assert(btn_events==0);
 setup(true);hold(1000);node.is_selected=false;for(unsigned t=1100;t<=4500;t+=100)sample(t,50,true);assert(btn_events==0);
 setup(true);hold(1000);lock_ok=false;sample(1100,50,true);lock_ok=true;for(unsigned t=1200;t<=4500;t+=100)sample(t,50,true);assert(btn_events==0);
 setup(true);queue_full=true;hold(3500);assert(btn_events==0);queue_full=false;sample(3600,50,true);assert(btn_events==0);
 setup(false);sample(0,50,true);sample(100,50,false);assert(btn_events==1&&raw_events==1);
 setup(false);sample(0,50,true);sample(100,70,true);sample(200,50,false);assert(btn_events==0);
 setup(false);node.is_selected=false;sample(0,50,true);assert(node.is_selected);sample(100,50,false);assert(btn_events==1);
 setup(false);act.selectables=NULL;act.twatch_stealth=true;act.touch_nav_area=&node;sample(0,50,true);sample(100,50,false);assert(!btn_events&&!raw_events);
 setup(false);act.selectables=NULL;act.twatch_stealth=true;act.touch_nav_area=&node;sample(0,20,true);sample(100,80,true);sample(200,80,false);assert(!btn_events&&!raw_events);
 setup(false);act.selectables=NULL;act.touch_nav_area=&node;sample(0,20,true);sample(100,80,true);sample(200,80,false);assert(!btn_events&&raw_events==1);
 setup(false);act.selectables=NULL;act.touch_nav_area=&node;act.twatch_nav_vertical=true;sample(0,20,true);sample(100,80,true);sample(200,80,false);assert(!btn_events&&!raw_events);
 setup(false);act.selectables=NULL;act.touch_nav_area=&node;sample(0,20,true);sample(100,80,true);++twatch_activity_generation;sample(200,80,false);assert(!btn_events&&!raw_events);
 setup(true);gui_orientation_flipped=true;sample(0,189,true);for(unsigned t=100;t<=3000;t+=100)sample(t,189,true);assert(btn_events==1);gui_orientation_flipped=false;
 setup(false);act.selectables=NULL;act.touch_nav_area=&node;act.root_node=&root_node;act.twatch_home_root=true;sample(0,120,true);sample(100,160,true);sample(200,160,false);assert(!btn_events&&raw_events==1);
 setup(false);act.selectables=NULL;act.touch_nav_area=&node;act.root_node=&root_node;act.twatch_home_root=true;sample(0,180,true);sample(100,150,true);sample(200,150,false);assert(!btn_events&&raw_events==1);
 setup(false);act.selectables=NULL;act.touch_nav_area=&node;act.root_node=&root_node;act.twatch_home_root=true;sample(0,120,true);sample(100,149,true);sample(200,149,false);assert(!btn_events&&!raw_events);
 setup(false);act.selectables=NULL;act.touch_nav_area=&node;act.root_node=&root_node;act.twatch_home_root=true;gui_touch_update(120,50,true);gui_touch_update(150,80,true);gui_touch_update(150,80,false);assert(!btn_events&&!raw_events);
 // PIN taps are consumed until the display has re-armed; no stale samples.
 setup(false);act.twatch_pin_mode=true;act.twatch_pin_armed=true;node.data.click_event_id=BTN_TWATCH_PIN_NEXT;
 sample(0,50,true);sample(100,50,false);assert(btn_events==1&&!raw_events&&!act.twatch_pin_armed);
 sample(120,50,true);act.twatch_pin_armed=true;sample(180,50,false);assert(btn_events==1);
 sample(300,50,true);sample(650,50,false);assert(btn_events==1);
 sample(800,50,true);sample(900,50,false);assert(btn_events==2&&!raw_events);
 setup(false);act.twatch_pin_mode=true;act.twatch_pin_armed=true;node.data.click_event_id=BTN_TWATCH_PIN_NEXT;
 wake=true;sample(0,50,true);sample(100,50,false);assert(!btn_events&&!raw_events);
 sample(200,50,true);++twatch_activity_generation;sample(300,50,false);assert(!btn_events);
 puts("PASS: legacy approval, navigation, stealth, and whole-content carousel swipes");
 return 0;
}
'''
    compile_run(headers+src[a:b]+test)


if __name__=='__main__':
    pin_model()
    pin_touch()
    touch_integration()
    ble_policy()
