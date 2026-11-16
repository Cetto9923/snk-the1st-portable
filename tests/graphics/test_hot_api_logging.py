import pathlib
import subprocess
import tempfile
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[2]


def function(source, signature):
    start = source.index(signature)
    end = source.index('{', start) + 1
    depth = 1
    while depth:
        depth += (source[end] == '{') - (source[end] == '}')
        end += 1
    return source[start:end]


class HotApiLoggingTests(unittest.TestCase):
    def test_device_limits_and_fences_keep_behavior_with_trace_disabled(self):
        device = (ROOT / 'src/graphics/nvn_device/nvn_device.c').read_text()
        queue = (ROOT / 'src/graphics/nvn_device/nvn_queue.c').read_text()
        table = device[device.index('static const int g_device_info[] = {'):device.index('void nvn_device_get_integer(')]
        program = r'''
#include <assert.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#define NVN_VOID_RETURN() ((void)0)
#define NVN_DEVICE_API_MAJOR_VERSION 53
#define NVN_DEVICE_API_MINOR_VERSION 311
static struct {unsigned calls;} s_device;
static struct {unsigned fences_taken;} s_stats;
static pthread_mutex_t s_queue_lock=PTHREAD_MUTEX_INITIALIZER;
static int trace_enabled,logs,fences;
static int nvn_trace_enabled(void){return trace_enabled;}
static int test_fprintf(FILE *file,const char *format,...){(void)file;(void)format;++logs;return 1;}
#define fprintf test_fprintf
static void nvn_sync_family_fence(void *sync){assert(sync==(void *)2);++fences;}
''' + table + function(device, 'void nvn_device_get_integer(') + function(queue, 'void nvn_queue_fence_sync(') + r'''
int main(void){
    int value=-1;
    for(unsigned i=0;i<1000;++i){
        nvn_device_get_integer(0,0x13,&value);assert(value==4);
        nvn_device_get_integer(0,0x14,&value);assert(value==8);
        nvn_queue_fence_sync((void *)1,(void *)2,0,1);
    }
    assert(logs==0 && fences==1000 && s_stats.fences_taken==1000 && s_device.calls==2000);
    trace_enabled=1;
    nvn_device_get_integer(0,0x13,&value);assert(value==4);
    nvn_queue_fence_sync((void *)1,(void *)2,0,1);
    assert(logs==2 && fences==1001 && s_stats.fences_taken==1001);
    trace_enabled=0;
    nvn_device_get_integer(0,0x60,&value);assert(value==0 && logs==3);
    nvn_device_get_integer(0,999,&value);assert(value==0 && logs==4);
    nvn_device_get_integer(0,0x13,0);assert(logs==5);
}
'''
        with tempfile.TemporaryDirectory() as directory:
            path = pathlib.Path(directory)
            (path / 'logging.c').write_text(program)
            subprocess.run(['clang', '-std=c11', '-Wall', '-Wextra', '-Werror',
                            '-fsanitize=address,undefined', str(path / 'logging.c'),
                            '-o', str(path / 'logging')], check=True, capture_output=True)
            subprocess.run([str(path / 'logging')], check=True, capture_output=True)


if __name__ == '__main__':
    unittest.main()
