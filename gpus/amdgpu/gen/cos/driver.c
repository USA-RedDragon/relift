#include <amdgpu.h>
#include <amdgpu_drm.h>
#include <assert.h>
#include <stdio.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>

enum {NUM=1}; static unsigned char code[1][CODE_BYTES];
#define OK(x) do { int rc=(x);if(rc){fprintf(stderr,"%s %d\n",#x,rc);exit(1);} }while(0)
static amdgpu_device_handle dev;
static amdgpu_context_handle ctx;
static amdgpu_bo_list_handle list;
static uint64_t addr[2];
static uint32_t *map[2];
static amdgpu_bo_handle bo[2];
enum {N=1<<22};
static void alloc(int i,uint64_t bytes){
struct amdgpu_bo_alloc_request req={.alloc_size=bytes,.phys_alignment=4096,.preferred_heap=AMDGPU_GEM_DOMAIN_GTT,.flags=AMDGPU_GEM_CREATE_CPU_ACCESS_REQUIRED};
amdgpu_va_handle va;
OK(amdgpu_bo_alloc(dev,&req,&bo[i]));
OK(amdgpu_va_range_alloc(dev,amdgpu_gpu_va_range_general,bytes,4096,0,&addr[i],&va,0));
OK(amdgpu_bo_va_op(bo[i],0,bytes,addr[i],AMDGPU_VM_PAGE_READABLE|(i?AMDGPU_VM_PAGE_WRITEABLE:AMDGPU_VM_PAGE_EXECUTABLE),AMDGPU_VA_OP_MAP));
OK(amdgpu_bo_cpu_map(bo[i],(void**)&map[i]));}
static void run(unsigned op,unsigned count,unsigned rep){
assert(count<=N && count>0 && count%64==0 && op<NUM);
uint64_t pgm=addr[0]+4096+4096*op,data=addr[1];
uint32_t words[]={0xc0067602,0x204,0,0,0,64,1,1,
0xc0027602,0x20c,pgm>>8,pgm>>40,
0xc0027602,0x212,0x000c0004,0x10084,
0xc0027602,0x240,data,data>>32,
0xc0031502,count/64,1,1,1,
0xc0001000,0,0xc0031000,0,0,0,0};
_Static_assert(sizeof words==128,"IB");
uint32_t offset=rep*128;memcpy((uint8_t*)map[0]+4096*(1+NUM)+offset,words,sizeof words);
assert(!memcmp(map[0]+1024*(1+op),code[op],sizeof code[0]));
struct amdgpu_cs_ib_info ib={.ib_mc_address=addr[0]+4096*(1+NUM)+offset,.size=32};
struct amdgpu_cs_request submit={.ip_type=AMDGPU_HW_IP_COMPUTE,.resources=list,.number_of_ibs=1,.ibs=&ib};
OK(amdgpu_cs_submit(ctx,0,&submit,1));
struct amdgpu_cs_fence fence={.context=ctx,.ip_type=submit.ip_type,.fence=submit.seq_no};
uint32_t done=0;OK(amdgpu_cs_query_fence_status(&fence,25000000000ull,0,&done));assert(done);}
int main(int argc,char **argv){setbuf(stdout,NULL);assert(argc>=4);int fd=open(argv[1],O_RDWR|O_CLOEXEC);assert(fd>=0);uint32_t major,minor;
OK(amdgpu_device_initialize(fd,&major,&minor,&dev));struct amdgpu_gpu_info gpu;OK(amdgpu_query_gpu_info(dev,&gpu));
printf("device=%04x mode=c0 IEEE=0 wave64\n",gpu.asic_id);assert(gpu.asic_id==strtoul(argv[2],0,16));
OK(amdgpu_cs_ctx_create(dev,&ctx));alloc(0,4096*(NUM+1)+1024*128);alloc(1,N*24ull);memset(map[1],0x57,N*24ull);OK(amdgpu_bo_list_create(dev,2,bo,NULL,&list));
FILE *f=fopen("probe.bin","rb");assert(f && !fseek(f,CODE_BYTES*atoi(argv[3]),SEEK_SET) && fread(code,1,sizeof code,f)==sizeof code);fclose(f);
for(int k=0;k<NUM;k++)memcpy(map[0]+1024*(k+1),code[k],sizeof code[0]);

assert(argc>=6);
unsigned begin = strtoul(argv[4],0,10), end = strtoul(argv[5],0,10);
assert(begin < end && end <= 1024);
FILE *out=fopen("canonical-delta.bin","wb"); assert(out);
unsigned long long failures=0, total=0;
uint32_t deltas[4096];
for(unsigned shard=begin;shard<end;shard++){
    uint32_t base=shard<<22, expo=(base>>23)&255;
    int e=(int)expo-127;
    unsigned half_bits=(e>=-1 && e<=22) ? (unsigned)(22-e) : 0;
    unsigned keep=expo>=111 && expo<126 && !(base>>31);
    for(unsigned l=0;l<N;l++){
        uint32_t x=base+l,m=x&0x7fffff,ref=x&0x7fffffff,flip=0;
        if(expo<111 || expo>=150) ref=0;
        else if(expo>=126){
            uint32_t mant=m|0x800000,frac=mant&((1u<<half_bits)-1);
            flip=((mant>>half_bits)&1u)<<31;
            if(frac){
                unsigned high=31u-__builtin_clz(frac);
                ref=(uint32_t)(e-23+(int)high+127)<<23 | ((frac<<(23-high))&0x7fffff);
            } else ref=0;
        }
        uint32_t *p=map[1]+6*l;
        p[0]=x; p[1]=ref; p[2]=flip;
    }
    run(0,N,0);
    unsigned misses=0;
    uint32_t prev=0, mode=0;
    for(unsigned l=0;l<N;l++){
        uint32_t *p=map[1]+6*l,x=base+l;
        assert(p[0]==x && p[5]==(x^0x12345678u));
        if(l==0) mode=p[2];
        else assert(p[2]==mode);
        uint32_t got=p[3], ref=p[4], mant=x&0x7fffff;
        uint32_t flip=0;
        if(expo>=126 && expo<150) flip=(((mant|0x800000)>>half_bits)&1u)<<31;
        uint32_t want=expo==255?(mant?x:0xffc00000u):(ref?ref^flip:0);
        if(got!=want){
            if(failures+misses<32) printf("DIFF %08x %08x %08x ref %08x %08x\n",x,got,want,p[1],ref);
            misses++;
        }
        if(keep){
            deltas[l%4096]=got-prev;
            prev=got;
            if((l&4095)==4095) assert(fwrite(deltas,sizeof deltas,1,out)==1);
        }
    }
    assert((mode&0x9ffu)==0xc0u);
    failures+=misses;
    total+=N;
    printf("SHARD %u %08x %08x mode=%08x mismatches=%u kept=%u\n",shard,base,base+N-1,mode,misses,keep?N:0);
}
assert(fclose(out)==0);
printf("NATIVE_TOTAL %llu mismatches=%llu\n",total,failures);
return 0;}
