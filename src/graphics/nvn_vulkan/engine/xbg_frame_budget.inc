// Bounded diagnostic stream. CPU times use the game-frame CSV clock.
namespace frame_budget {
struct Row {
    char kind;
    uint64_t frame, id, a, b, c, p0, p1, p2, p3, p4;
};
static Row rows[4096];
size_t count=0, dropped=0;
unsigned pending=0;
uint64_t first=0,last=0;
bool pass_queries=false;

void reset() {
    count=dropped=pending=0;
    first=last=0;
    pass_queries=false;
}

uint64_t ns() {
    timespec stamp{};
    clock_gettime(CLOCK_MONOTONIC, &stamp);
    return uint64_t(stamp.tv_sec)*1000000000+uint64_t(stamp.tv_nsec);
}
bool measures(uint64_t frame) { return first && frame>=first && frame<=last; }
void add(Row row) {
    if (count < sizeof(rows)/sizeof(rows[0])) rows[count++]=row;
    else ++dropped;
}
void arm(uint64_t previous, unsigned frames, bool sample_passes) {
    if (first || !frames || frames>16) return;
    first=previous+3;
    last=first+frames-1;
    count=dropped=pending=0;
    pass_queries=sample_passes;
    if (sample_passes) {
        pass_prof_grass_only=false;
        pass_prof_enabled=true;
        pass_prof_period=1;
        pass_prof_next=first-1;
        pass_prof_until=last;
        pass_prof_frame=UINT64_MAX;
    }
    xbg_logf("T97 FRAME_BUDGET armed first=%llu last=%llu passes=%d",
             (unsigned long long)first,(unsigned long long)last,int(pass_queries));
}
void present(uint64_t frame, const std::string &base) {
    if (measures(frame)) add({'F',frame,0,ns(),0,0,0,0,0,0,0});
    if (!first || frame<last || (pending && frame<last+60)) return;
    const std::string path=base+"/frame-budget-"+std::to_string(getpid())+"-"+std::to_string(first)+".csv";
    FILE *file=fopen(path.c_str(),"wx");
    bool ok=file && fputs("kind,frame,id,a,b,c,p0,p1,p2,p3,p4\n",file)>=0;
    for(size_t i=0;i<count && ok;++i) {
        const Row &r=rows[i];
        ok=fprintf(file,"%c,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu\n",r.kind,
            (unsigned long long)r.frame,(unsigned long long)r.id,
            (unsigned long long)r.a,(unsigned long long)r.b,(unsigned long long)r.c,
            (unsigned long long)r.p0,(unsigned long long)r.p1,(unsigned long long)r.p2,
            (unsigned long long)r.p3,(unsigned long long)r.p4)>=0;
    }
    if (file) ok=fclose(file)==0 && ok;
    xbg_logf("T97 FRAME_BUDGET file=%s first=%llu last=%llu rows=%zu dropped=%zu outstanding=%u ok=%d",
             path.c_str(),(unsigned long long)first,(unsigned long long)last,count,dropped,pending,int(ok));
    first=last=0;
}
} // namespace frame_budget
