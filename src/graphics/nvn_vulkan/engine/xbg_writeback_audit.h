// Writeback audit counters. Diagnostic only: they count, they never change a decision.
//
// The bytes a writeback copies are published into guest memory, so "was this copy
// needed" is a question about the guest's own declarations and about which later
// writeback already carries the same range. These counters measure both without
// touching the skip rules. They live in a header so the host contract test can
// compile and run the same counting code against its own pending list.
#pragma once
#include <cstddef>
#include <cstdint>
#include <vector>
#include "xbg_writeback_policy.h"

enum WbAuditReason{
    WB_AUDIT_R_OLD_MODIFIED=0,        // the entry itself carries an audited prefix
    WB_AUDIT_R_COVERED_BY_MODIFIED=1, // a newer entry covers it, but that one is partial
    WB_AUDIT_R_CROSS_SLOT=2,          // only a newer entry of another slot covers it
    WB_AUDIT_R_NO_COVER=3,            // nothing newer carries this range
    WB_AUDIT_R_SUPERSEDED=4,          // the rule should have skipped it; a non-zero value means the two scans disagree
    WB_AUDIT_R_COUNT=5};
enum WbAuditPath{WB_AUDIT_P_RETIRE=0,WB_AUDIT_P_RESOLVE=1,WB_AUDIT_P_COUNT=2};
enum WbAuditTrigger{WB_AUDIT_T_SLOT=0,WB_AUDIT_T_PREFLIGHT=1,WB_AUDIT_T_ACCESS=2,WB_AUDIT_T_COMPLETE=3,WB_AUDIT_T_OTHER=4,WB_AUDIT_T_COUNT=5};

inline uint64_t wb_audit_calls=0;
inline uint64_t wb_audit_path_bytes[WB_AUDIT_P_COUNT]={0,0};   // 0 = retire slot, 1 = resolve_pending
inline uint64_t wb_audit_path_calls[WB_AUDIT_P_COUNT]={0,0};
inline uint64_t wb_audit_prefix_bytes=0;   // copied only the audited modified prefix
inline uint64_t wb_audit_full_bytes=0;     // copied the whole declared range
inline uint64_t wb_audit_widened_bytes=0;  // prefix widened to the full range by an image alias
inline uint64_t wb_audit_reason_bytes[WB_AUDIT_R_COUNT]={0,0,0,0,0};
inline uint64_t wb_audit_reason_calls[WB_AUDIT_R_COUNT]={0,0,0,0,0};
inline uint64_t wb_audit_hist[6]={0,0,0,0,0,0};   // <4K <64K <256K <1M <4M >=4M
inline uint64_t wb_audit_trigger_calls[WB_AUDIT_T_COUNT]={0,0,0,0,0};
inline uint64_t wb_audit_trigger_bytes[WB_AUDIT_T_COUNT]={0,0,0,0,0};
inline uint64_t wb_audit_scan_truncations=0;     // the reason scan hit its cap
// The guest memory pools the writebacks publish into, keyed by the base the
// engine knows them under. The flags behind those bases are the guest's own
// declaration and live in the device log, not here: nothing here decides.
struct WbAuditPool{uintptr_t base=0;uint64_t bytes=0;uint64_t copied=0,calls=0;};
inline WbAuditPool wb_audit_pools[16];
inline int wb_audit_pool_count=0;
inline uint64_t wb_audit_outside_bytes=0,wb_audit_outside_calls=0;
// What the caller is applying, so the reason scan looks at the same list the
// skip decision looked at.
inline int wb_audit_path=WB_AUDIT_P_RETIRE;
inline int wb_audit_trigger=WB_AUDIT_T_OTHER;
// The caller knows the list and the index, so it computes the reason; the copy
// consumes the reasons in the order the entries are applied.
inline std::vector<int> wb_audit_reason_queue;
inline size_t wb_audit_reason_queue_pos=0;
inline void wb_audit_reason_queue_reset(){wb_audit_reason_queue.clear();wb_audit_reason_queue_pos=0;}
inline void wb_audit_reason_queue_push(int reason){wb_audit_reason_queue.push_back(reason);}
inline int wb_audit_reason_queue_next(){
    return wb_audit_reason_queue_pos<wb_audit_reason_queue.size()?wb_audit_reason_queue[wb_audit_reason_queue_pos++]:WB_AUDIT_R_NO_COVER;
}

// A guest memory pool the engine was told about. The base is the address the
// guest uses for it, which is where its writebacks land.
inline void wb_audit_pool_note(uintptr_t base,uint64_t bytes){
    for(int i=0;i<wb_audit_pool_count;++i)if(wb_audit_pools[i].base==base){wb_audit_pools[i].bytes=bytes;return;}
    if(wb_audit_pool_count>=(int)(sizeof(wb_audit_pools)/sizeof(wb_audit_pools[0])))return;
    WbAuditPool &p=wb_audit_pools[wb_audit_pool_count++];
    p.base=base;p.bytes=bytes;
}

// Why the completed-writeback rule did not supersede an entry. The scan mirrors
// xbg_wb_completed_superseded()'s own, so the names match what the policy saw.
template<class Pending>
inline int wb_audit_reason(const std::vector<Pending> &list,size_t index,bool same_slot){
    if(index>=list.size())return WB_AUDIT_R_NO_COVER;
    const Pending &old=list[index];
    if(old.modified_bytes)return WB_AUDIT_R_OLD_MODIFIED;
    bool covered=false,covered_by_modified=false,cross_slot=false;
    static const size_t kWbAuditScanCap=64;
    size_t scanned=0;
    for(size_t j=index+1;j<list.size()&&scanned<kWbAuditScanCap;++j,++scanned){
        const Pending &newer=list[j];
        if(!xbg_wb_contains(newer.addr,newer.bytes,old.addr,old.bytes))continue;
        if(same_slot&&newer.slot!=old.slot){cross_slot=true;continue;}
        if(newer.modified_bytes){covered_by_modified=true;continue;}
        covered=true;
    }
    if(list.size()>index+1+kWbAuditScanCap)++wb_audit_scan_truncations;
    if(covered)return WB_AUDIT_R_SUPERSEDED;
    if(cross_slot)return WB_AUDIT_R_CROSS_SLOT;
    if(covered_by_modified)return WB_AUDIT_R_COVERED_BY_MODIFIED;
    return WB_AUDIT_R_NO_COVER;
}

// What one applied writeback copied and where it was published.
inline void wb_audit_record(uint64_t addr,uint64_t bytes,uint64_t declared,bool prefix_only,int reason){
    ++wb_audit_calls;
    wb_audit_path_bytes[wb_audit_path]+=bytes;
    ++wb_audit_path_calls[wb_audit_path];
    if(prefix_only&&bytes==declared)wb_audit_widened_bytes+=bytes;
    else if(prefix_only)wb_audit_prefix_bytes+=bytes;
    else wb_audit_full_bytes+=bytes;
    size_t b=size_t(bytes);
    if(b<4096)++wb_audit_hist[0];else if(b<65536)++wb_audit_hist[1];else if(b<262144)++wb_audit_hist[2];
    else if(b<1048576)++wb_audit_hist[3];else if(b<4194304)++wb_audit_hist[4];else ++wb_audit_hist[5];
    if(reason<0||reason>=WB_AUDIT_R_COUNT)reason=WB_AUDIT_R_NO_COVER;
    wb_audit_reason_bytes[reason]+=bytes;
    ++wb_audit_reason_calls[reason];
    // Which guest memory the result is published into.
    int slot=-1;
    for(int i=0;i<wb_audit_pool_count;++i)
        if(wb_audit_pools[i].base<=addr&&addr-wb_audit_pools[i].base<wb_audit_pools[i].bytes){slot=i;break;}
    if(slot>=0){wb_audit_pools[slot].copied+=bytes;++wb_audit_pools[slot].calls;}
    else{wb_audit_outside_bytes+=bytes;++wb_audit_outside_calls;}
}

// Clear every counter for the next measurement window. The pool registry stays:
// it is filled when the guest's pools are registered, not per window.
inline void wb_audit_reset(){
    wb_audit_calls=0;
    for(auto &c:wb_audit_path_bytes)c=0;
    for(auto &c:wb_audit_path_calls)c=0;
    wb_audit_prefix_bytes=wb_audit_full_bytes=wb_audit_widened_bytes=0;
    for(auto &c:wb_audit_reason_bytes)c=0;
    for(auto &c:wb_audit_reason_calls)c=0;
    for(auto &c:wb_audit_hist)c=0;
    for(auto &c:wb_audit_trigger_calls)c=0;
    for(auto &c:wb_audit_trigger_bytes)c=0;
    wb_audit_scan_truncations=0;
    wb_audit_outside_bytes=wb_audit_outside_calls=0;
    wb_audit_reason_queue_reset();
    for(auto &p:wb_audit_pools){p.copied=0;p.calls=0;}
}
