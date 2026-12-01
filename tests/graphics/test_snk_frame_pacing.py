import pathlib
import subprocess
import tempfile
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[2]


class FramePacingTests(unittest.TestCase):
    def test_elapsed_sleep_interruption_deadlines_and_unthrottled_override(self):
        source = (ROOT / 'src/graphics/nvn_vulkan/engine/xbg_game.cpp').read_text()
        start = source.index('static uint64_t xbg_frame_pace()')
        end = source.index('// gfx-flame-diag:', start)
        program = r'''
#include <cassert>
#include <atomic>
#include <cerrno>
#include <cstdint>
#include <ctime>
static uint64_t s_target_frame_ns=33333333,s_next_present_ns,fake_now=1000000000;
static uint32_t s_pace_check_counter;
static int s_sampled_frame_rate=0;
static std::atomic<int> s_selected_frame_rate{0};
static unsigned refreshes,sleeps;
static bool interrupt_next;
static bool platform_pacing;
extern "C" int ffrs_frame_pacing_active(){return platform_pacing;}
static void xbg_refresh_target_fps(int selected_fps){
    ++refreshes;
    if(selected_fps==30 || selected_fps==0){
        if(s_target_frame_ns!=33333333)s_next_present_ns=0;
        s_target_frame_ns=33333333;
    }
    else if(selected_fps==60)s_target_frame_ns=16666666;
}
static int clock_read(clockid_t,struct timespec *time){time->tv_sec=fake_now/1000000000;time->tv_nsec=fake_now%1000000000;return 0;}
static int sleep_for(const struct timespec *request,struct timespec *remaining){
    ++sleeps;uint64_t ns=uint64_t(request->tv_sec)*1000000000+uint64_t(request->tv_nsec);
    if(interrupt_next){interrupt_next=false;fake_now+=ns/2;ns-=ns/2;remaining->tv_sec=ns/1000000000;remaining->tv_nsec=ns%1000000000;errno=EINTR;return -1;}
    fake_now+=ns;return 0;
}
static uint64_t expected_sleep(uint64_t now,uint64_t deadline){
    uint64_t diff=deadline-now;
    return diff>500000?diff-250000:0;
}
#define clock_gettime clock_read
#define nanosleep sleep_for
''' + source[start:end] + r'''
int main(){
    assert(xbg_frame_pace()==0 && sleeps==0 && refreshes==1);
    assert(s_next_present_ns==1033333333);
    assert(xbg_desired_present_time_ns()==1066666666);
    fake_now+=10000000;
    uint64_t sleep_start=fake_now;
    interrupt_next=true;
    uint64_t expected_elapsed=expected_sleep(fake_now,s_next_present_ns);
    assert(xbg_frame_pace()==expected_elapsed && sleeps==2);
    assert(fake_now==sleep_start+expected_elapsed && s_next_present_ns==1066666666);
    fake_now=s_next_present_ns+3*s_target_frame_ns;
    uint64_t stall=fake_now;assert(xbg_frame_pace()==0);
    assert(s_next_present_ns==stall+s_target_frame_ns);
    fake_now+=1000000;
    assert(xbg_frame_pace()==s_target_frame_ns-1250000);
    // A 40 ms frame at a 60 FPS target used to produce three 8 ms recovery
    // frames. Keep a full interval after the stall instead.
    s_selected_frame_rate.store(60);s_next_present_ns=2016666666;
    fake_now=2040000000;
    assert(xbg_frame_pace()==0 && s_next_present_ns==2056666666);
    for(unsigned i=0;i<3;++i){
        uint64_t previous_deadline=s_next_present_ns;
        fake_now+=8000000;
        uint64_t expected=expected_sleep(fake_now,previous_deadline);
        assert(xbg_frame_pace()==expected);
        assert(s_next_present_ns==previous_deadline+s_target_frame_ns);
    }
    uint64_t deadline=s_next_present_ns;
    fake_now=deadline+250000;assert(xbg_frame_pace()==0);
    assert(s_next_present_ns==fake_now+s_target_frame_ns);
    deadline=s_next_present_ns;fake_now=deadline+1000000;
    assert(xbg_frame_pace()==0);
    assert(s_next_present_ns==fake_now+s_target_frame_ns);
    deadline=s_next_present_ns;fake_now=deadline+s_target_frame_ns;
    assert(xbg_frame_pace()==0);
    assert(s_next_present_ns==fake_now+s_target_frame_ns);
    platform_pacing=true;unsigned paced_sleeps=sleeps;
    assert(xbg_frame_pace()==0 && sleeps==paced_sleeps);
    assert(xbg_desired_present_time_ns()==0);
    platform_pacing=false;
    s_selected_frame_rate.store(0);s_target_frame_ns=0;s_next_present_ns=0;
    unsigned before=sleeps;refreshes=0;assert(xbg_frame_pace()==0 && sleeps==before);
    for(unsigned i=0;i<60;++i)xbg_frame_pace();
    assert(refreshes==2);
    assert(xbg_desired_present_time_ns()==s_next_present_ns+s_target_frame_ns);
    s_selected_frame_rate.store(30);xbg_frame_pace();s_next_present_ns=0;
    assert(xbg_desired_present_time_ns()==0);
    s_selected_frame_rate.store(1);s_target_frame_ns=33333333;
    s_next_present_ns=UINT64_MAX-s_target_frame_ns;
    assert(xbg_desired_present_time_ns()==UINT64_MAX);
    ++s_next_present_ns;assert(xbg_desired_present_time_ns()==0);
}
'''
        with tempfile.TemporaryDirectory() as directory:
            path = pathlib.Path(directory)
            (path / 'pace.cpp').write_text(program)
            executable = path / 'pace'
            built = subprocess.run(['clang++', '-std=c++17',
                                    '-fsanitize=address,undefined',
                                    str(path / 'pace.cpp'), '-o', str(executable)],
                                   capture_output=True, text=True)
            self.assertEqual(built.returncode, 0, built.stderr)
            ran = subprocess.run([str(executable)], capture_output=True, text=True)
            self.assertEqual(ran.returncode, 0, ran.stderr)


if __name__ == '__main__':
    unittest.main()
