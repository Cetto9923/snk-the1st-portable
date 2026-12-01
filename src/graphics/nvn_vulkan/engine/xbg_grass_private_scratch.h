#pragma once
#include <spirv-tools/libspirv.hpp>
#include <array>
#include <cstdint>
#include <map>
#include <unordered_map>
#include <vector>

namespace grass_scratch {
constexpr unsigned local_size=64;
using LaneIndices=std::array<uint32_t,local_size>;
struct Instruction {
    size_t offset=0;
    unsigned size=0, op=0, type=0, id=0;
    std::vector<unsigned> uses;
};
struct Module {
    size_t next=5;
    std::vector<Instruction> instructions;
    std::unordered_map<uint32_t,size_t> defs;
    const std::vector<uint32_t> &words;
    explicit Module(const std::vector<uint32_t> &source):words(source){}
    const uint32_t *at(const Instruction &i) const {return words.data()+i.offset;}
    const Instruction &def(uint32_t id) const {
        static const Instruction missing{};
        const auto it=defs.find(id);
        return it==defs.end()?missing:instructions[it->second];
    }
    static spv_result_t parse(void *user,const spv_parsed_instruction_t *p) {
        auto &m=*static_cast<Module*>(user);
        if(!p->num_words || m.next+p->num_words>m.words.size())return SPV_ERROR_INVALID_BINARY;
        Instruction i{m.next,p->num_words,p->opcode,p->type_id,p->result_id,{}};
        for(unsigned j=0;j<p->num_operands;++j){
            const auto &operand=p->operands[j];
            if(operand.type==SPV_OPERAND_TYPE_ID || operand.type==SPV_OPERAND_TYPE_TYPE_ID ||
               operand.type==SPV_OPERAND_TYPE_SCOPE_ID || operand.type==SPV_OPERAND_TYPE_MEMORY_SEMANTICS_ID)
                i.uses.push_back(operand.offset);
        }
        if(i.id && !m.defs.emplace(i.id,m.instructions.size()).second)return SPV_ERROR_INVALID_ID;
        m.next+=p->num_words;
        m.instructions.push_back(std::move(i));
        return SPV_SUCCESS;
    }
};
struct IndexProof {
    const Module &module;
    uint32_t invocation=0;
    std::map<uint32_t,LaneIndices> known;
    bool eval(uint32_t value,LaneIndices &result,unsigned depth=0) {
        if(depth>24)return false;
        if(auto prior=known.find(value);prior!=known.end()){result=prior->second;return true;}
        const auto &i=module.def(value);
        const auto &type=module.def(i.type);
        if(type.op!=21 || type.size!=4 || module.at(type)[2]!=32)return false;
        const auto *a=module.at(i);
        switch(i.op){
        case 43: // 32-bit constant
            if(i.size!=4)return false;
            result.fill(a[3]);break;
        case 61:{ // load of a LocalInvocationId component
            const auto &ptr=module.def(a[3]);
            if(i.size!=4 || ptr.op!=65 || ptr.size!=5 || module.at(ptr)[3]!=invocation)return false;
            LaneIndices component;
            if(!eval(module.at(ptr)[4],component,depth+1))return false;
            if(component[0]>2)return false;
            for(unsigned lane=0;lane<local_size;++lane){
                if(component[lane]!=component[0])return false;
                result[lane]=component[lane]==0?lane:0;
            }
            break;
        }
        case 124: // bitcast of a 32-bit integer
            if(i.size!=4 || !eval(a[3],result,depth+1))return false;
            break;
        case 128: case 130: case 132: case 194: case 196: case 199:{
            LaneIndices left,right;
            if(i.size!=5 || !eval(a[3],left,depth+1) || !eval(a[4],right,depth+1))return false;
            for(unsigned lane=0;lane<local_size;++lane){
                uint32_t x=left[lane],y=right[lane];
                switch(i.op){
                case 128:result[lane]=x+y;break;
                case 130:result[lane]=x-y;break;
                case 132:result[lane]=x*y;break;
                case 194:if(y>=32)return false;result[lane]=x>>y;break;
                case 196:if(y>=32)return false;result[lane]=x<<y;break;
                case 199:result[lane]=x&y;break;
                }
            }
            break;
        }
        default:return false;
        }
        known.emplace(value,result);
        return true;
    }
};
struct Block {
    std::vector<uint32_t> predecessors;
    std::vector<std::pair<unsigned,bool>> accesses;
    uint32_t in=0,out=0;
};
inline bool initialized(const std::map<uint32_t,Block> &blocks,uint32_t entry,unsigned slots) {
    auto flow=blocks;
    const uint32_t all=slots==32?~0u:(1u<<slots)-1u;
    for(auto &[id,b]:flow)if(id!=entry)b.in=b.out=all;
    bool changed=true;
    while(changed){
        changed=false;
        for(auto &[id,b]:flow){
            uint32_t incoming=id==entry?0:all;
            if(id!=entry && b.predecessors.empty())return false;
            if(id!=entry)for(uint32_t predecessor:b.predecessors)incoming&=flow.at(predecessor).out;
            uint32_t output=incoming;
            for(const auto &[slot,store]:b.accesses)if(store)output|=1u<<slot;
            if(b.in!=incoming || b.out!=output){b.in=incoming;b.out=output;changed=true;}
        }
    }
    for(auto &[id,b]:flow){
        uint32_t assigned=b.in;
        for(const auto &[slot,store]:b.accesses){
            if(store)assigned|=1u<<slot;
            else if(!(assigned&(1u<<slot)))return false;
        }
    }
    return true;
}
inline bool rewrite(std::vector<uint32_t> &words) {
    constexpr auto env=SPV_ENV_VULKAN_1_1;
    if(words.size()<5 || words[0]!=0x07230203 || words[1]!=0x00010300 || words[3]>1000000)return false;
    spvtools::SpirvTools tools(env);
    if(!tools.Validate(words))return false;
    Module m(words);
    auto context=spvContextCreate(env);
    if(!context)return false;
    auto result=spvBinaryParse(context,&m,words.data(),words.size(),nullptr,Module::parse,nullptr);
    spvContextDestroy(context);
    if(result!=SPV_SUCCESS || m.next!=words.size())return false;
    uint32_t scratch=0,invocation=0,entry=0,entry_fn=0,mode_fn=0;
    unsigned workgroups=0,functions=0,local_modes=0,entries=0;
    for(const auto &i:m.instructions){
        const auto *a=m.at(i);
        if(i.op==15 && i.size>=4 && a[1]==5){entry_fn=a[2];++entries;}
        if(i.op==16 && i.size==6 && a[2]==17 && a[3]==local_size && a[4]==1 && a[5]==1){mode_fn=a[1];++local_modes;}
        if(i.op==71 && i.size==4 && a[2]==11 && a[3]==27)invocation=a[1];
        if(i.op==59 && i.size==4 && a[3]==4){scratch=i.id;++workgroups;}
        if(i.op==54){if(i.id!=entry_fn)return false;++functions;}
        if(i.op==248 && !entry)entry=i.id;
        if(i.op==224 || i.op==225)return false;
    }
    if(!entry || !entry_fn || mode_fn!=entry_fn || !invocation || workgroups!=1 || functions!=1 || local_modes!=1 || entries!=1)return false;
    const auto &ptr=m.def(m.def(scratch).type);
    if(ptr.op!=32 || ptr.size!=4 || m.at(ptr)[2]!=4)return false;
    const auto &arr=m.def(m.at(ptr)[3]);
    if(arr.op!=28 || arr.size!=4)return false;
    const uint32_t item=m.at(arr)[2];
    const auto &integer=m.def(item),&length=m.def(m.at(arr)[3]);
    if(integer.op!=21 || integer.size!=4 || m.at(integer)[2]!=32 || length.op!=43 || length.size!=4)return false;
    const unsigned count=m.at(length)[3];
    if(count==0 || count>8192)return false;
    // Prove all lanes own distinct scratch words before changing storage class.
    IndexProof proof{m,invocation,{}};
    std::map<LaneIndices,unsigned> unique;
    std::vector<bool> owned(count,false);
    std::unordered_map<uint32_t,unsigned> aliases;
    for(const auto &i:m.instructions){
        const auto *a=m.at(i);
        for(unsigned use:i.uses)if(a[use]==scratch){
            if(i.op!=65 || i.size!=5 || use!=3)return false;
            const auto &ref=m.def(i.type);
            if(ref.op!=32 || ref.size!=4 || m.at(ref)[2]!=4 || m.at(ref)[3]!=item)return false;
            LaneIndices indices;
            if(!proof.eval(a[4],indices))return false;
            const auto [slot,new_slot]=unique.emplace(indices,unsigned(unique.size()));
            if(new_slot)for(unsigned p:indices){
                if(p>=count || owned[p])return false;
                owned[p]=true;
            }
            aliases[i.id]=slot->second;
        }
    }
    if(unique.empty() || unique.size()>32)return false;
    std::map<uint32_t,Block> blocks;
    uint32_t active=0;
    for(const auto &i:m.instructions){
        const auto *a=m.at(i);
        if(i.op==248){active=i.id;blocks.try_emplace(active);}
        if(i.op==56)active=0;
        for(unsigned use:i.uses)if(auto alias=aliases.find(a[use]);alias!=aliases.end()){
            const bool store=i.op==62 && i.size==3 && use==1;
            const bool load=i.op==61 && i.size==4 && use==3 && i.type==item;
            if(!active || (!store && !load))return false;
            blocks[active].accesses.push_back({alias->second,store});
        }
    }
    for(const auto &i:m.instructions){
        const auto *a=m.at(i);
        if(i.op==248)active=i.id;
        if(i.op==56)active=0;
        std::vector<uint32_t> targets;
        if(i.op==249 && i.size==2)targets.push_back(a[1]);
        else if(i.op==250 && (i.size==4 || i.size==6)){targets.push_back(a[2]);targets.push_back(a[3]);}
        else if(i.op==251 && i.size>=3){for(unsigned use:i.uses)if(use>=2)targets.push_back(a[use]);}
        for(uint32_t to:targets){
            if(!active || !blocks.count(to) || to==entry)return false;
            blocks[to].predecessors.push_back(active);
        }
    }
    if(!initialized(blocks,entry,unsigned(unique.size())))return false;

    if(unique.size()!=24 || aliases.size()!=24)return false;

    uint32_t next=words[3],fn_pointer=0;
    for(const auto &i:m.instructions){
        const auto *a=m.at(i);
        if(i.op==32 && i.size==4 && a[2]==7 && a[3]==item)fn_pointer=i.id;
    }
    const bool new_pointer=fn_pointer==0;
    if(new_pointer)fn_pointer=next++;
    const uint32_t var_base=next;next+=unsigned(unique.size());
    std::vector<uint32_t> local(words.begin(),words.begin()+5);
    local[3]=next;
    for(const auto &i:m.instructions){
        const auto *a=m.at(i);
        if((i.op==59 && i.id==scratch) || (i.op==65 && aliases.count(i.id)))continue;
        if(new_pointer && i.op==54)local.insert(local.end(),{(4u<<16)|32u,fn_pointer,7,item});
        size_t at=local.size();local.insert(local.end(),a,a+i.size);
        for(unsigned use:i.uses)if(aliases.count(a[use]))local[at+use]=var_base+aliases.at(a[use]);
        if(i.op==248 && i.id==entry)for(unsigned j=0;j<unique.size();++j)
            local.insert(local.end(),{(4u<<16)|59u,fn_pointer,var_base+j,7});
    }
    if(!tools.Validate(local))return false;
    words.swap(local);
    return true;
}
}
