#pragma once
#include <cstdint>
#include <cstring>
#include <vector>
#include <unordered_map>
#include <unordered_set>

// The audited exposure pass reads the first 32 bits of its RG32F history
// image, then bitcasts that value back to float. Read the native image type
// and preserve those register bits at the existing result ID.
inline bool xbg_snk_exposure_float_read(std::vector<uint32_t> &words){
    if(words.size()<5 || words[0]!=0x07230203u || words[3]==UINT32_MAX)return false;
    const std::vector<uint32_t> expected[]={
        {9u<<16|25u,34,1,1,0,0,0,2,33},
        {4u<<16|59u,35,37,0},
        {4u<<16|61u,34,4804,37},
        {6u<<16|98u,4809,4810,4804,4808,0}};
    size_t sites[4]={};unsigned matched[4]={};
    for(size_t i=5;i<words.size();){
        const uint32_t count=words[i]>>16;
        if(!count || count>words.size()-i)return false;
        for(unsigned site=0;site<4;++site){
            const auto &instruction=expected[site];
            if(count==instruction.size() && !std::memcmp(words.data()+i,instruction.data(),count*4)){
                sites[site]=i;++matched[site];
            }
        }
        i+=count;
    }
    for(unsigned count:matched)if(count!=1)return false;
    std::vector<uint32_t> result=words;
    result[sites[0]+2]=4; // OpTypeFloat 32
    result[sites[0]+8]=6; // Rg32f
    const uint32_t temporary=result[3]++;
    result[sites[3]+1]=5; // vec4<float>
    result[sites[3]+2]=temporary;
    result.insert(result.begin()+sites[3]+6,{4u<<16|124u,4809,4810,temporary});
    result.insert(result.begin()+5,{2u<<16|17u,49}); // StorageImageExtendedFormats
    words.swap(result);
    return true;
}

// The audited 1024-invocation sorting kernel reads each shared-memory
// compare/swap phase in its barrier's entry block, then conditionally writes.
// Complete all those reads before any invocation starts the writes.
inline bool xbg_snk_sort_read_barriers(std::vector<uint32_t> &words){
    if(words.size()<5 || words[0]!=0x07230203u)return false;
    std::unordered_set<uint32_t> shared_pointers;
    bool shared_variable=false,workgroup_scope=false,shared_semantics=false;
    unsigned shared_variables=0;
    for(size_t i=5;i<words.size();){
        const uint32_t count=words[i]>>16,op=words[i]&65535u;
        if(!count || count>words.size()-i)return false;
        if(op==59 && count>=4 && words[i+3]==4){
            ++shared_variables;
            shared_variable=count==4 && words[i+1]==32 && words[i+2]==34;
        }
        if(op==43 && count==4 && words[i+1]==1){
            if(words[i+2]==5436 && words[i+3]==2)workgroup_scope=true;
            if(words[i+2]==5437 && words[i+3]==264)shared_semantics=true;
        }
        if(op==65 && count>=5 && words[i+3]==34){
            if(count!=5 || words[i+1]!=5348)return false;
            shared_pointers.insert(words[i+2]);
        }
        i+=count;
    }
    if(!shared_variable || shared_variables!=1 || !workgroup_scope || !shared_semantics)return false;
    std::vector<size_t> sites;
    uint32_t block=0,barrier_block=0;
    size_t last_read_end=0;
    bool wrote=false,reads_uniform=true;
    unsigned barriers=0;
    for(size_t i=5;i<words.size();){
        const uint32_t count=words[i]>>16,op=words[i]&65535u;
        if(op==248 && count==2)block=words[i+1];
        if(op==224){
            if(count!=4 || words[i+1]!=5436 || words[i+2]!=5436 || words[i+3]!=5437)return false;
            ++barriers;barrier_block=block;last_read_end=0;wrote=false;reads_uniform=true;
        }else if(op==61 && count>=4 && shared_pointers.count(words[i+3])){
            if(wrote)return false;
            if(!barrier_block || block!=barrier_block)reads_uniform=false;
            last_read_end=i+count;
        }else if(op==62 && count>=3 && shared_pointers.count(words[i+1])){
            if(last_read_end && !wrote){
                if(!reads_uniform)return false;
                sites.push_back(last_read_end);
            }
            wrote=true;
        }
        i+=count;
    }
    if(barriers!=67 || sites.size()!=66)return false;
    for(auto site=sites.rbegin();site!=sites.rend();++site)
        words.insert(words.begin()+*site,{4u<<16|224u,5436,5436,5437});
    return true;
}

// The Falcom culling kernel already has an atomic increment per invocation
// for divergent destination rows. Use that path for uniform rows as well.
// The subgroup aggregation path dropped visible instances on the Honor GPU.
// Match the audited result and scope, and accept earlier specialized bundles.
inline bool xbg_snk_scalar_instance_counter(std::vector<uint32_t> &words,
    uint32_t result=6985,uint32_t predicate=6984){
    if(words.size()<5 || words[0]!=0x07230203u)return false;
    uint32_t bool_type=0,false_value=0,subgroup_scope=0;
    size_t target=words.size();
    unsigned all_count=0;
    for(size_t i=5;i<words.size();){
        const uint32_t count=words[i]>>16,op=words[i]&65535u;
        if(!count || count>words.size()-i)return false;
        if(op==20 && count==2)bool_type=words[i+1];
        if(op==42 && count==3 && words[i+1]==bool_type)false_value=words[i+2];
        if(op==43 && count==4 && words[i+3]==3)subgroup_scope=words[i+2];
        if(op==334){
            ++all_count;
            if(count==5 && words[i+1]==bool_type && words[i+2]==result &&
               words[i+3]==subgroup_scope && words[i+4]==predicate)target=i;
        }
        i+=count;
    }
    if(!false_value || all_count!=1 || target==words.size())return false;
    words[target]=(4u<<16)|83u; // OpCopyObject bool result false
    words[target+3]=false_value;
    words.erase(words.begin()+target+4);
    return true;
}

// The measured Falcom luminance histogram gained millions of counts in its
// shared/warp aggregation path. Keep its original pixel-to-bin calculation,
// add one directly to the global bin for each sampled pixel, then return at
// the existing workgroup barrier. The original 400x225 sample has 90000 counts.
// Accept the original and earlier scalar-counter bundles, with exact sites.
inline bool xbg_snk_global_histogram(std::vector<uint32_t> &words){
    if(words.size()<5 || words[0]!=0x07230203u || words.back()!=((1u<<16)|56u) ||
       words[3]<=617 || words[3]==UINT32_MAX)return false;
    uint32_t false_value=0;size_t first_function=words.size();
    size_t votes[2]={words.size(),words.size()},pointer=words.size(),exit=words.size();
    bool boolean=false,scope=false,true_value=false,global_pointer=false;
    unsigned all_count=0,raw_votes=0;
    for(size_t i=5;i<words.size();){
        const uint32_t n=words[i]>>16,op=words[i]&65535u;
        if(!n || n>words.size()-i)return false;
        if(op==20 && n==2 && words[i+1]==83)boolean=true;
        if(op==42 && n==3 && words[i+1]==83)false_value=words[i+2];
        if(op==41 && n==3 && words[i+1]==83 && words[i+2]==465)true_value=true;
        if(op==43 && n==4 && words[i+1]==1 && words[i+2]==464 && words[i+3]==3)scope=true;
        if(op==32 && n==4 && words[i+1]==589 && words[i+2]==2 && words[i+3]==1)global_pointer=true;
        if(op==54 && first_function==words.size())first_function=i;
        if(op==334)++all_count;
        if((op==334 || op==83) && n>=3 && (words[i+2]==502 || words[i+2]==617)){
            const unsigned which=words[i+2]==502?0:1;
            if(votes[which]!=words.size() || words[i+1]!=83)return false;
            if(op==334){
                if(n!=5 || words[i+3]!=464 || words[i+4]!=(which?616u:501u))return false;
                ++raw_votes;
            }else if(n!=4 || !false_value || words[i+3]!=false_value)return false;
            votes[which]=i;
        }
        if(op==65 && n>=3 && words[i+2]==511){
            const uint32_t local[]={413,511,31,510},global[]={589,511,26,314,510};
            if(pointer!=words.size() || !((n==5 && !std::memcmp(words.data()+i+1,local,sizeof(local))) ||
               (n==6 && !std::memcmp(words.data()+i+1,global,sizeof(global)))))return false;
            pointer=i;
        }
        if((op==168 || op==83) && n>=3 && words[i+2]==543){
            if(exit!=words.size() || n!=4 || words[i+1]!=83 ||
               (op==168?words[i+3]!=542:words[i+3]!=465))return false;
            exit=i;
        }
        i+=n;
    }
    if(!boolean || !scope || !true_value || !global_pointer || all_count!=raw_votes ||
       votes[0]==words.size() || votes[1]==words.size() || pointer==words.size() ||
       exit==words.size() || first_function==words.size())return false;
    if(!raw_votes && (words[pointer]>>16)==6 && (words[exit]&65535u)==83)return false;
    const bool add_false=!false_value;
    if(add_false)false_value=words[3];
    std::vector<uint32_t> out(words.begin(),words.begin()+5);out.reserve(words.size()+4);
    if(add_false)++out[3];
    for(size_t i=5;i<words.size();){
        const uint32_t n=words[i]>>16;
        if(i==first_function && add_false)out.insert(out.end(),{(3u<<16)|42u,83,false_value});
        if(i==votes[0] || i==votes[1])out.insert(out.end(),{(4u<<16)|83u,83,words[i+2],false_value});
        else if(i==pointer)out.insert(out.end(),{(6u<<16)|65u,589,511,26,314,510});
        else if(i==exit)out.insert(out.end(),{(4u<<16)|83u,83,543,465});
        else out.insert(out.end(),words.begin()+i,words.begin()+i+n);
        i+=n;
    }
    words.swap(out);return true;
}

// The exact FFRS histogram kernel scans workgroup memory. On Adreno 735 its
// memory-only barrier omitted 64 entries in measured frames; workgroup execution
// barriers before and after the shared load preserve all lanes. Match the
// original bundle's precise instruction IDs and constants, so an unfamiliar
// shader or user override is left untouched rather than patched by guesswork.
inline bool xbg_ffrs_histogram_workgroup_sync(std::vector<uint32_t> &w){
    if(w.size()<5 || w[0]!=0x07230203u)return false;
    size_t mem=size_t(-1),load=size_t(-1);bool scope=false,sem=false,oldsem=false;
    for(size_t i=5;i<w.size();){uint32_t n=w[i]>>16,op=w[i]&65535u;if(!n || i+n>w.size())return false;
        if(op==43 && n==4 && w[i+1]==1){if(w[i+2]==2179 && w[i+3]==2)scope=true;if(w[i+2]==2180 && w[i+3]==264)sem=true;if(w[i+2]==4618 && w[i+3]==3400)oldsem=true;}
        if(op==225 && n==3 && w[i+1]==2179 && w[i+2]==4618){if(mem!=size_t(-1))return false;mem=i;}
        if(op==61 && n==4 && w[i+1]==1 && w[i+2]==4629 && w[i+3]==4628){if(load!=size_t(-1))return false;load=i;}
        i+=n;
    }
    if(!scope || !sem || !oldsem || mem==size_t(-1) || load==size_t(-1) || load<=mem || load-mem>80)return false;
    std::vector<uint32_t> out;out.reserve(w.size()+5);
    out.insert(out.end(),w.begin(),w.begin()+mem);
    const uint32_t barrier[]={4u<<16|224u,2179,2179,2180};out.insert(out.end(),barrier,barrier+4);
    out.insert(out.end(),w.begin()+mem+3,w.begin()+load+4);out.insert(out.end(),barrier,barrier+4);
    out.insert(out.end(),w.begin()+load+4,w.end());w.swap(out);return true;
}

// FFRS texel-buffer numeric facts observed on the real device. These kernels
// use raw Maxwell register bits, but the translator's sampler declarations
// default to FP32. Only the observed bindings are specialized; float/half
// bindings in the same modules retain their original declarations.
struct XbgFfrsIntegerFact { const char *key; uint32_t binding,scalar; bool storage; };
inline constexpr XbgFfrsIntegerFact xbg_ffrs_integer_facts[]={
    {"876dd0820a7ad8fa",29,2,false},
    {"876dd0820a7ad8fa",53,2,true},
    {"664748e31a2dfad9",11,1,true},
    {"b673e10f3da2451c",17,1,false},
    {"b673e10f3da2451c",35,2,false},
    {"b673e10f3da2451c",41,1,true},
    {"b673e10f3da2451c",47,2,true},
    {"5b0df93f0a696a7f",11,1,true},
    {"ef4326df31036d24",11,1,false},
    {"ef4326df31036d24",17,1,true},
    {"527f4a4f540bfc19",11,1,false},
    {"527f4a4f540bfc19",17,1,true},
    {"70a97cd190a8738f",11,1,false},
    {"70a97cd190a8738f",17,1,false},
    {"70a97cd190a8738f",23,1,false},
    {"70a97cd190a8738f",29,1,true},
    {"70a97cd190a8738f",35,1,true},
    {"9bee7f09d6c655c3",11,1,false},
    {"9bee7f09d6c655c3",17,1,false},
    {"9bee7f09d6c655c3",29,1,true},
    {"9bee7f09d6c655c3",35,1,true},
    {"3b6302a58b86a34a",47,1,true},
    {"da4ffe0a328303aa",17,1,true},
    // Particle vertex shaders (stage 0): Niagara raw uint instance index buffer
    {"be4e89a0687ae37c",18,1,false},
    {"431a6183c3565f66",18,1,false},
    {"1e222af40b26bd25",18,1,false},
    {"26aef111ba3b3c4e",12,1,false},
    {"b0284572b5f180f2",18,1,false},
    {"8b27994fdc0e32c9",12,1,false}
};
// Falcom's deferred lighting reads three packed UINT G-buffers. Honor C8
// TONE_METADATA_IMAGE confirms RGBA8_UINT / RGBA8_UINT / RG16_UINT views;
// each live fetched component immediately recovers its integer register bits.
inline constexpr XbgFfrsIntegerFact xbg_snk_deferred_integer_facts[]={
    {"183334461b277951",10,1,false},
    {"183334461b277951",16,1,false},
    {"183334461b277951",22,1,false},
    {"d570bb4317514317",10,1,false},
    {"d570bb4317514317",16,1,false},
    {"2d7e3573bedf9da7",10,1,false},
    {"2d7e3573bedf9da7",16,1,false},
    {"b1f81dd152eeb00d",10,1,false},
    {"b1f81dd152eeb00d",16,1,false},
    {"c6a10e2925f6657e",10,1,false}
};
inline uint32_t xbg_ffrs_integer_fact(uint32_t stage,const char *key,uint32_t binding){
    if(stage==4 && key)for(const auto &f:xbg_snk_deferred_integer_facts)
        if(binding==f.binding && !std::strcmp(key,f.key))return f.scalar;
    if((stage==5 || stage==0) && key)for(const auto &f:xbg_ffrs_integer_facts)
        if(binding==f.binding && !std::strcmp(key,f.key))return f.scalar;
    return 0;
}

// These integer image bindings were observed on the device, and their fetches
// immediately recover Maxwell register bits with float-to-int bitcasts.
inline uint32_t xbg_ffrs_uint_binding(uint32_t stage,const char *key){
    if(!key)return ~0u;
    if(stage==5){
        if(!std::strcmp(key,"ee333831da910601"))return 17;
        if(!std::strcmp(key,"c1e92bc373efae07"))return 11;
    }
    if(stage!=4)return ~0u;
    if(!std::strcmp(key,"1b69b9b28f994df3"))return 10;
    if(!std::strcmp(key,"78e88a70347e22dc"))return 46;
    if(!std::strcmp(key,"062df44b75d37d76"))return 58;
    if(!std::strcmp(key,"9b0acd9875f7c44a"))return 22;
    return ~0u;
}
inline uint32_t xbg_ffrs_uint_store_binding(uint32_t stage,const char *key){
    if(stage!=5 || !key)return ~0u;
    if(!std::strcmp(key,"ee333831da910601"))return 23;
    if(!std::strcmp(key,"c1e92bc373efae07"))return 17;
    return ~0u;
}

struct XbgIntegerImageTypes {
    uint32_t image=0,sampled=0,pointer=0;
    std::vector<uint32_t> declarations;
    std::unordered_set<size_t> moved;
};
// Non-aggregate SPIR-V types must be unique. Reuse an existing integer image
// type chain, moving a later declaration before the newly typed variable when
// necessary. This preserves IDs and every other descriptor's declaration.
inline XbgIntegerImageTypes xbg_integer_image_types(const std::vector<uint32_t> &w,size_t image_pos,size_t pointer_pos,size_t variable_pos,uint32_t scalar,bool sampled,uint32_t &bound){
    XbgIntegerImageTypes r;size_t image_at=size_t(-1),sampled_at=size_t(-1),pointer_at=size_t(-1),scalar_at=size_t(-1);
    uint32_t image_n=w[image_pos]>>16;
    for(size_t i=5;i<w.size();){uint32_t n=w[i]>>16,op=w[i]&65535u;
        if(op==21 && w[i+1]==scalar)scalar_at=i;
        if(op==25 && n==image_n && w[i+2]==scalar){bool equal=true;for(uint32_t j=3;j<n;j++)equal=equal && w[i+j]==w[image_pos+j];if(equal){r.image=w[i+1];image_at=i;}}
        i+=n;
    }
    if(!r.image)r.image=bound++;
    if(sampled){
        for(size_t i=5;i<w.size();){uint32_t n=w[i]>>16,op=w[i]&65535u;if(op==27 && n==3 && w[i+2]==r.image){r.sampled=w[i+1];sampled_at=i;}i+=n;}
        if(!r.sampled)r.sampled=bound++;
    }
    uint32_t pointee=sampled?r.sampled:r.image;
    for(size_t i=5;i<w.size();){uint32_t n=w[i]>>16,op=w[i]&65535u;if(op==32 && n==4 && w[i+2]==w[pointer_pos+2] && w[i+3]==pointee){r.pointer=w[i+1];pointer_at=i;}i+=n;}
    if(!r.pointer)r.pointer=bound++;
    auto move=[&](size_t at){if(at!=size_t(-1) && at>variable_pos){r.declarations.insert(r.declarations.end(),w.begin()+at,w.begin()+at+(w[at]>>16));r.moved.insert(at);}};
    move(scalar_at);
    if(image_at==size_t(-1)){size_t at=r.declarations.size();r.declarations.insert(r.declarations.end(),w.begin()+image_pos,w.begin()+image_pos+image_n);r.declarations[at+1]=r.image;r.declarations[at+2]=scalar;}else move(image_at);
    if(sampled){if(sampled_at==size_t(-1))r.declarations.insert(r.declarations.end(),{(3u<<16)|27u,r.sampled,r.image});else move(sampled_at);}
    if(pointer_at==size_t(-1))r.declarations.insert(r.declarations.end(),{(4u<<16)|32u,r.pointer,w[pointer_pos+2],pointee});else move(pointer_at);
    return r;
}

// Clone only the selected descriptor's type chain. Other float textures in the
// same module must keep their original sampled type and arithmetic.
inline int xbg_spirv_integer_fetch(std::vector<uint32_t> &w,uint32_t binding,uint32_t scalar){
    if(scalar!=1 && scalar!=2)return -1;
    if(w.size()<5 || w[0]!=0x07230203u)return -1;
    std::unordered_map<uint32_t,size_t> def;uint32_t variable=0,uint32=0,float4=0,uint4=0;
    for(size_t i=5;i<w.size();){uint32_t n=w[i]>>16,op=w[i]&65535u;if(!n || i+n>w.size())return -1;
        if(op>=19 && op<=33 && n>=2)def[w[i+1]]=i;
        if(op==59 && n>=4)def[w[i+2]]=i;
        if(op==71 && n==4 && w[i+2]==33 && w[i+3]==binding)variable=w[i+1];
        if(op==21 && n==4 && w[i+2]==32 && w[i+3]==uint32_t(scalar==2))uint32=w[i+1];i+=n;
    }
    if(!variable || !uint32 || !def.count(variable))return -1;
    size_t vi=def[variable];if((w[vi]&65535u)!=59 || !def.count(w[vi+1]))return -1;
    size_t pi=def[w[vi+1]];if((w[pi]&65535u)!=32 || !def.count(w[pi+3]))return -1;
    size_t si=def[w[pi+3]];if((w[si]&65535u)!=27 || !def.count(w[si+2]))return -1;
    size_t ii=def[w[si+2]];if((w[ii]&65535u)!=25 || !def.count(w[ii+2]))return -1;
    size_t fi=def[w[ii+2]];if((w[fi]&65535u)!=22 || w[fi+2]!=32)return -1;
    for(size_t i=5;i<w.size();){uint32_t n=w[i]>>16,op=w[i]&65535u;
        if(op==23 && n==4 && w[i+3]==4){if(w[i+2]==w[ii+2])float4=w[i+1];if(w[i+2]==uint32)uint4=w[i+1];}i+=n;
    }
    if(!float4)return -1;
    uint32_t bound=w[3];auto types=xbg_integer_image_types(w,ii,pi,vi,uint32,true,bound);uint32_t image=types.image,sampled=types.sampled,pointer=types.pointer;bool add_vector=!uint4;if(add_vector)uint4=bound++;
    std::unordered_set<uint32_t> loads,images;int fetches=0;
    for(size_t i=5;i<w.size();){uint32_t n=w[i]>>16,op=w[i]&65535u;
        if(op==61 && n>=4 && w[i+3]==variable)loads.insert(w[i+2]);
        if(op==100 && n==4 && loads.count(w[i+3]))images.insert(w[i+2]);i+=n;
    }
    std::vector<uint32_t> out(w.begin(),w.begin()+5);
    for(size_t i=5;i<w.size();){uint32_t n=w[i]>>16,op=w[i]&65535u;
        if(types.moved.count(i)){i+=n;continue;}
        if(i==vi){
            out.insert(out.end(),types.declarations.begin(),types.declarations.end());
            if(add_vector)out.insert(out.end(),{(4u<<16)|23u,uint4,uint32,4u});
        }
        size_t at=out.size();out.insert(out.end(),w.begin()+i,w.begin()+i+n);
        if(i==vi)out[at+1]=pointer;
        if(op==61 && loads.count(w[i+2]))out[at+1]=sampled;
        if(op==100 && images.count(w[i+2]))out[at+1]=image;
        if(op==95 && n>=5 && images.count(w[i+3])){
            if(w[i+1]!=float4)return -1;uint32_t raw=bound++;out[at+1]=uint4;out[at+2]=raw;
            out.insert(out.end(),{(4u<<16)|124u,float4,w[i+2],raw});++fetches;
        }
        i+=n;
    }
    if(fetches<1)return -1;out[3]=bound;w.swap(out);return fetches;
}
inline int xbg_spirv_uint_fetch(std::vector<uint32_t> &w,uint32_t binding){
    return xbg_spirv_integer_fetch(w,binding,1);
}

// Storage counterparts of the two proven volumetric-lightmap UINT fetches.
// Keep the original coordinate/value calculations; only carry their raw bits
// through a Vulkan-conformant uvec4 image write, avoiding float conversion.
inline int xbg_spirv_integer_storage(std::vector<uint32_t> &w,uint32_t binding,uint32_t scalar){
    if(scalar!=1 && scalar!=2)return -1;
    if(w.size()<5 || w[0]!=0x07230203u)return -1;
    std::unordered_map<uint32_t,size_t> def;uint32_t variable=0,uint32=0,float4=0,uint4=0;
    for(size_t i=5;i<w.size();){uint32_t n=w[i]>>16,op=w[i]&65535u;if(!n || i+n>w.size())return -1;
        if(op>=19 && op<=33 && n>=2)def[w[i+1]]=i;
        if(op==59 && n>=4)def[w[i+2]]=i;
        if(op==71 && n==4 && w[i+2]==33 && w[i+3]==binding)variable=w[i+1];
        if(op==21 && n==4 && w[i+2]==32 && w[i+3]==uint32_t(scalar==2))uint32=w[i+1];i+=n;
    }
    if(!variable || !uint32 || !def.count(variable))return -1;
    size_t vi=def[variable];if((w[vi]&65535u)!=59 || !def.count(w[vi+1]))return -1;
    size_t pi=def[w[vi+1]];if((w[pi]&65535u)!=32 || !def.count(w[pi+3]))return -1;
    size_t ii=def[w[pi+3]];if((w[ii]&65535u)!=25 || w[ii+7]!=2 || !def.count(w[ii+2]))return -1;
    size_t fi=def[w[ii+2]];if((w[fi]&65535u)!=22 || w[fi+2]!=32)return -1;
    for(size_t i=5;i<w.size();){uint32_t n=w[i]>>16,op=w[i]&65535u;
        if(op==23 && n==4 && w[i+3]==4){if(w[i+2]==w[ii+2])float4=w[i+1];if(w[i+2]==uint32)uint4=w[i+1];}i+=n;
    }
    if(!float4)return -1;
    uint32_t bound=w[3];auto types=xbg_integer_image_types(w,ii,pi,vi,uint32,false,bound);uint32_t image=types.image,pointer=types.pointer;bool add_vector=!uint4;if(add_vector)uint4=bound++;
    std::unordered_set<uint32_t> loads;
    for(size_t i=5;i<w.size();){uint32_t n=w[i]>>16,op=w[i]&65535u;if(op==61 && n>=4 && w[i+3]==variable)loads.insert(w[i+2]);i+=n;}
    if(loads.empty())return -1;int stores=0,reads=0;std::vector<uint32_t> out(w.begin(),w.begin()+5);
    for(size_t i=5;i<w.size();){uint32_t n=w[i]>>16,op=w[i]&65535u;
        if(types.moved.count(i)){i+=n;continue;}
        if(i==vi){out.insert(out.end(),types.declarations.begin(),types.declarations.end());if(add_vector)out.insert(out.end(),{(4u<<16)|23u,uint4,uint32,4u});}
        uint32_t raw=0;if(op==99 && n>=4 && loads.count(w[i+1])){raw=bound++;out.insert(out.end(),{(4u<<16)|124u,uint4,raw,w[i+3]});++stores;}
        size_t at=out.size();out.insert(out.end(),w.begin()+i,w.begin()+i+n);
        if(i==vi)out[at+1]=pointer;if(op==61 && loads.count(w[i+2]))out[at+1]=image;if(raw)out[at+3]=raw;
        if(op==98 && n>=5 && loads.count(w[i+3])){
            if(w[i+1]!=float4)return -1;uint32_t fetched=bound++;out[at+1]=uint4;out[at+2]=fetched;
            out.insert(out.end(),{(4u<<16)|124u,float4,w[i+2],fetched});++reads;
        }
        i+=n;
    }
    if(!stores && !reads)return -1;out[3]=bound;w.swap(out);return stores+reads;
}
inline int xbg_spirv_uint_store(std::vector<uint32_t> &w,uint32_t binding){
    return xbg_spirv_integer_storage(w,binding,1);
}

// FFRS's stencil-channel extractor fetches an integer stencil texel through a
// translator-declared float image, then bitcasts the fetched bits back to int.
// Vulkan requires a uint sampled type for a stencil-aspect image view. Preserve
// every original operation by fetching uvec4 and bitcasting its bits to the old
// vec4 result. This exact bundle is proven by runtime STENCIL+RRRR bindings.
// Return 0 for other modules, 1 for the repair, -1 for an unexpected bundle.
// Inspect a sampled descriptor before specializing it. Updated APKs also load
// already-specialized shader bundles delivered by earlier diagnostic runs.
inline int xbg_spirv_sampled_scalar(const std::vector<uint32_t> &words,uint32_t binding){
    if(words.size()<5 || words[0]!=0x07230203u)return -1;
    std::unordered_map<uint32_t,size_t> definitions;uint32_t variable=0;
    for(size_t i=5;i<words.size();){uint32_t n=words[i]>>16,op=words[i]&65535u;if(!n || i+n>words.size())return -1;
        if(op>=19 && op<=33 && n>=2)definitions[words[i+1]]=i;
        if(op==59 && n>=4)definitions[words[i+2]]=i;
        if(op==71 && n==4 && words[i+2]==33 && words[i+3]==binding){if(variable)return -1;variable=words[i+1];}
        i+=n;
    }
    auto definition=[&](uint32_t id,uint32_t opcode,uint32_t minimum)->size_t{
        auto found=definitions.find(id);if(found==definitions.end() || (words[found->second]&65535u)!=opcode || (words[found->second]>>16)<minimum)return 0;return found->second;
    };
    size_t vi=definition(variable,59,4);if(!vi)return -1;
    size_t pi=definition(words[vi+1],32,4);if(!pi)return -1;
    size_t si=definition(words[pi+3],27,3);if(!si)return -1;
    size_t ii=definition(words[si+2],25,9);if(!ii)return -1;
    auto scalar=definitions.find(words[ii+2]);if(scalar==definitions.end())return -1;
    size_t ti=scalar->second;uint32_t op=words[ti]&65535u;
    if((words[ti]>>16)<3 || words[ti+2]!=32)return -1;
    if(op==22)return 0;
    if(op==21 && (words[ti]>>16)>=4 && words[ti+3]<=1)return words[ti+3]?2:1;
    return -1;
}
inline int xbg_spirv_ffrs_stencil(std::vector<uint32_t> &words,uint32_t stage,const char *key){
    if(stage==4 && key){
        int changed=0;
        for(const auto &fact:xbg_snk_deferred_integer_facts){
            if(std::strcmp(key,fact.key))continue;
            int scalar=xbg_spirv_sampled_scalar(words,fact.binding);
            if(scalar==1)continue;
            if(scalar!=0)return -1;
            int fetched=xbg_spirv_integer_fetch(words,fact.binding,1);if(fetched!=1)return -1;changed+=fetched;
        }
        if(changed)return changed;
    }
    if((stage==5 || stage==0) && key){
        int changed=0;
        for(const auto &f:xbg_ffrs_integer_facts)if(!std::strcmp(key,f.key)){
            int n=f.storage?xbg_spirv_integer_storage(words,f.binding,f.scalar):xbg_spirv_integer_fetch(words,f.binding,f.scalar);if(n<1)return -1;changed+=n;
        }
        if(changed)return changed;
    }
    uint32_t binding=xbg_ffrs_uint_binding(stage,key);
    uint32_t store=xbg_ffrs_uint_store_binding(stage,key);
    if(store!=~0u){
        int fetched=xbg_spirv_uint_fetch(words,binding);if(fetched<1)return -1;
        int stored=xbg_spirv_uint_store(words,store);if(stored<1)return -1;return fetched+stored;
    }
    if(binding!=~0u && binding!=10)return xbg_spirv_uint_fetch(words,binding);
    if(stage!=4 || !key || std::strcmp(key,"1b69b9b28f994df3"))return 0;
    if(words.size()<5 || words[0]!=0x07230203u)return -1;
    uint32_t float32=0,uint32=0,float4=0,uint4=0,image=0,images=0,fetches=0;
    for(size_t i=5;i<words.size();){uint32_t n=words[i]>>16,op=words[i]&65535u;if(!n || i+n>words.size())return -1;
        if(op==22 && n==3 && words[i+2]==32)float32=words[i+1];
        if(op==21 && n==4 && words[i+2]==32 && words[i+3]==0)uint32=words[i+1];
        if(op==25){++images;image=words[i+1];}
        if(op==95)++fetches;i+=n;
    }
    if(!float32 || !uint32 || images!=1 || fetches!=1)return -1;
    for(size_t i=5;i<words.size();){uint32_t n=words[i]>>16,op=words[i]&65535u;
        if(op==23 && n==4 && words[i+3]==4){if(words[i+2]==float32)float4=words[i+1];if(words[i+2]==uint32)uint4=words[i+1];}i+=n;
    }
    if(!float4)return -1;
    uint32_t bound=words[3];bool add_vector=!uint4;if(add_vector)uint4=bound++;
    std::vector<uint32_t> out(words.begin(),words.begin()+5);bool inserted=!add_vector;
    for(size_t i=5;i<words.size();){uint32_t n=words[i]>>16,op=words[i]&65535u;
        if(op==54 && !inserted){out.insert(out.end(),{(4u<<16)|23u,uint4,uint32,4u});inserted=true;}
        size_t at=out.size();out.insert(out.end(),words.begin()+i,words.begin()+i+n);
        if(op==25 && words[i+1]==image){if(n<9 || words[i+2]!=float32)return -1;out[at+2]=uint32;}
        if(op==95){if(n<5 || words[i+1]!=float4)return -1;uint32_t result=words[i+2],raw=bound++;out[at+1]=uint4;out[at+2]=raw;out.insert(out.end(),{(4u<<16)|124u,float4,result,raw});}
        i+=n;
    }
    if(!inserted)return -1;out[3]=bound;words.swap(out);return 1;
}
