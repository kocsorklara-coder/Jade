"""Host checks for the integrated GDK allowlist and revised transport buffer logic."""
from pathlib import Path
import subprocess
import tempfile
import re

MAIN = Path(__file__).resolve().parents[1] / 'main'


def fn(source, name):
    start = source.index(name)
    return source[start:source.index('\n}', start) + 2]


def run(source):
    with tempfile.TemporaryDirectory() as work:
        work = Path(work)
        (work / 'test.c').write_text(source)
        subprocess.run(['cc', '-std=gnu11', '-O1', '-g', '-Wall', '-Wextra', '-Werror',
                        '-fsanitize=undefined', str(work/'test.c'), '-o', str(work/'test')], check=True)
        subprocess.run([str(work/'test')], check=True)


def gdk():
    src = (MAIN/'process/sign_message.c').read_text()
    defs = '\n'.join(re.findall(r'^#define GDK_CHALLENGE_.*$', src, re.M))
    file_sign = fn(src, 'int sign_message_file(')
    rpc = fn(src, 'void sign_message_process(')
    assert re.search(r'confirm_sign_message\(ptr, msg_len, pathstr, message_hash, sizeof\(message_hash\), false,', file_sign)
    assert re.search(r'confirm_sign_message\(\s*message, msg_len, pathstr, message_hash, sizeof\(message_hash\), true,', rpc)
    assert 'if (allow_gdk_login && is_gdk_login_challenge(msg, msg_len, pathstr))' in src
    run('#include <assert.h>\n#include <stdbool.h>\n#include <string.h>\n#include <stdio.h>\n#define JADE_ASSERT assert\n'
        + defs + '\n' + fn(src, 'static inline bool is_gdk_login_challenge(') + r'''
int main(void) {
 char msg[GDK_CHALLENGE_LENGTH+1]; memset(msg,'x',sizeof(msg));
 memcpy(msg,GDK_CHALLENGE_PREFIX,strlen(GDK_CHALLENGE_PREFIX)); msg[GDK_CHALLENGE_LENGTH]=0;
 assert(is_gdk_login_challenge(msg,32,GDK_CHALLENGE_PATH));
 assert(!is_gdk_login_challenge(msg,31,GDK_CHALLENGE_PATH));
 assert(!is_gdk_login_challenge(msg,33,GDK_CHALLENGE_PATH));
 assert(!is_gdk_login_challenge(msg,32,"m/1195487518/0"));
 assert(!is_gdk_login_challenge(msg,32,"m/1195487519"));
 msg[0]='X'; assert(!is_gdk_login_challenge(msg,32,GDK_CHALLENGE_PATH));
 puts("V10 GDK: exact prefix, length, path and file/RPC call-site gating PASS");
}
''')


def transport():
    src = (MAIN/'wire.c').read_text()
    # Use a length-prefixed mock parser to isolate the actual buffer loop.
    # This is not a CBOR parser, serial/BLE driver or end-to-end RPC test.
    run(r'''
#include <assert.h>
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include <string.h>
#include <stdio.h>
#define MAX_INPUT_MSG_SIZE 16
#define JADE_ASSERT assert
#define JADE_LOGD(...) ((void)0)
#define TIMEOUT_TICKS 2000
#define wally_bzero(p,n) memset((p),0,(n))
typedef uint32_t TickType_t;
typedef struct { uint8_t source; int value; } cbor_msg_t;
static TickType_t now;
static unsigned count,rejects;
static uint8_t seen[16];
static TickType_t xTaskGetTickCount(void) { return now; }
static size_t get_msg_len(cbor_msg_t* ctx,const uint8_t* d,size_t n) {
 if(!n || d[0]<2 || d[0]>n) return 0;
 ctx->value=d[1]; return d[0];
}
static bool rpc_request_valid(int* value) { return *value != 0xff; }
static bool handle_immediate_message(cbor_msg_t* ctx) { (void)ctx; return false; }
static bool jade_process_push_in_message(uint8_t* d,size_t n) {
 assert(d[0]==9 && n==d[1]+1u); seen[count++]=d[2]; return true;
}
static void reject_data(cbor_msg_t* ctx,const char* why,size_t len) { (void)ctx;(void)why;assert(len);++rejects; }
static void idletimer_register_activity(bool ui) { assert(!ui); }
''' + fn(src, 'void handle_data(') + r'''
int main(void) {
 uint8_t buf[MAX_INPUT_MSG_SIZE+1]={9}; size_t pos=0; TickType_t last=0;
 uint8_t first[]={3,10,6,2,11,3,12}; memcpy(buf+1,first,sizeof(first));
 handle_data(buf,&pos,sizeof(first),&last);
 assert(count==2&&seen[0]==10&&seen[1]==11&&pos==2&&buf[1]==3&&buf[2]==12);
 buf[1+pos]=9; handle_data(buf,&pos,1,&last);
 assert(count==3&&seen[2]==12&&pos==0);
 for(size_t i=1;i<sizeof(buf);i++) assert(!buf[i]);
 uint8_t badgood[]={2,255,2,13}; memcpy(buf+1,badgood,sizeof(badgood));
 handle_data(buf,&pos,sizeof(badgood),&last); assert(count==4&&seen[3]==13&&rejects==1&&pos==0);
 buf[1]=0; handle_data(buf,&pos,1,&last); assert(pos==1);
 now=2001; buf[2]=2;buf[3]=14; handle_data(buf,&pos,2,&last);
 assert(count==5&&seen[4]==14&&rejects==2&&pos==0);
 memset(buf+1,0,MAX_INPUT_MSG_SIZE);handle_data(buf,&pos,MAX_INPUT_MSG_SIZE,&last);
 assert(rejects==3&&pos==0);
 puts("V10 transport: concatenated, fragmented, invalid, stale and full buffer PASS");
}
''')


if __name__ == '__main__':
    gdk()
    transport()
