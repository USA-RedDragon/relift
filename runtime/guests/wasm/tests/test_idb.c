#include "idb.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

static unsigned upgraded, opened, committed, aborted;
static rlw_val call(rlw_realm *r, rlw_val self, const char *name, rlw_val *args, unsigned n)
{
    rlw_val fn = rlw_get(r,self,name);
    assert(rlw_kind(r,fn)==RLW_K_FUNCTION);
    rlw_val result = rlw_call(r,fn,self,args,n);
    rlw_release(r,fn);
    return result;
}

static rlw_val event(rlw_realm *r, void *data, rlw_val self, const rlw_val *a, unsigned n)
{
    assert(n==1);
    rlw_val target = rlw_get(r,a[0],"target");
    assert(target==self);
    rlw_release(r,target);
    (*(unsigned *)data)++;
    if (data==&upgraded) {
        rlw_val db = rlw_get(r,self,"result"), name = rlw_string(r,"tiles",5);
        rlw_val store = call(r,db,"createObjectStore",&name,1);
        assert(rlw_instanceof(r,store,"IDBObjectStore"));
        rlw_release(r,store); rlw_release(r,name); rlw_release(r,db);
    }
    return RLW_UNDEFINED;
}

static void watch(rlw_realm *r, rlw_val obj, const char *name, unsigned *counter)
{
    rlw_val args[]={rlw_string(r,name,strlen(name)),rlw_function(r,event,counter)};
    call(r,obj,"addEventListener",args,2);
    rlw_release(r,args[0]); rlw_release(r,args[1]);
}

static void session(const char *file, int write)
{
    rlw_realm *r=rlw_realm_new();
    rlw_loop *loop=rlw_loop_new(r,NULL,NULL);
    rlw_val factory=rlw_idb_new(loop,file);
    rlw_val a[]={rlw_string(r,"weather",7),rlw_number(r,1)};
    rlw_val open=call(r,factory,"open",a,2);
    rlw_set(r,open,"onupgradeneeded",rlw_function(r,event,&upgraded));
    watch(r,open,"success",&opened);
    assert(rlw_get(r,open,"result")==RLW_UNDEFINED);
    rlw_loop_run_once(loop);
    assert(upgraded==1 && opened==(write ? 1u : 2u));
    rlw_val db=rlw_get(r,open,"result"), names=rlw_get(r,db,"objectStoreNames");
    rlw_val args[]={rlw_string(r,"tiles",5),rlw_string(r,"readwrite",9)};
    assert(call(r,names,"contains",args,1)==RLW_TRUE);
    rlw_val tx=call(r,db,"transaction",args,write?2:1);
    watch(r,tx,"complete",&committed);
    rlw_val store=call(r,tx,"objectStore",args,1);
    rlw_val kv[]={rlw_string(r,"a\0b",3),rlw_string(r,"key",3)};
    rlw_val req=write ? call(r,store,"put",kv,2) : call(r,store,"get",kv+1,1);
    rlw_val bound=rlw_instance(r,"IDBKeyRange");
    rlw_set(r,bound,"lower",rlw_retain(r,kv[1]));
    rlw_set(r,bound,"upper",rlw_retain(r,kv[1]));
    rlw_val keys = call(r,store,"getAllKeys",&bound,1);
    rlw_set(r,bound,"lower",rlw_string(r,"z",1));
    rlw_set(r,bound,"upper",rlw_string(r,"zz",2));
    rlw_val outside=call(r,store,"getAll",&bound,1);
    rlw_release(r,bound);
    rlw_val values = call(r,store,"getAll",NULL,0);
    rlw_loop_run_once(loop);
    rlw_val names_out = rlw_get(r,keys,"result"), values_out = rlw_get(r,values,"result");
    rlw_val missing=rlw_get(r,outside,"result");
    assert(rlw_kind(r,missing)==RLW_K_ARRAY && !rlw_length(r,missing));
    rlw_release(r,missing); rlw_release(r,outside);
    assert(rlw_length(r,names_out)==1 && rlw_length(r,values_out)==1);
    rlw_val first_key = rlw_index(r,names_out,0), first_value = rlw_index(r,values_out,0);
    assert(!strcmp(rlw_str(r,first_key,NULL),"key"));
    assert(!memcmp(rlw_str(r,first_value,NULL),"a\0b",3));
    rlw_release(r,first_key); rlw_release(r,first_value);
    rlw_release(r,names_out); rlw_release(r,values_out);
    rlw_release(r,keys); rlw_release(r,values);
    assert(committed==(write ? 1u : 2u));
    rlw_val result=rlw_get(r,req,"result");
    size_t len;
    const char *s=rlw_str(r,result,&len);
    assert(s && len==3 && !memcmp(s,write ? "key" : "a\0b",3));
    if (write) {
        rlw_val t=call(r,db,"transaction",args,2);
        watch(r,t,"abort",&aborted);
        rlw_val st=call(r,t,"objectStore",args,1);
        rlw_release(r,call(r,st,"delete",kv+1,1));
        call(r,t,"abort",NULL,0);
        rlw_loop_run_once(loop);
        assert(aborted==1);
        rlw_release(r,st); rlw_release(r,t);
    }
    for (unsigned i=0;i<2;i++) { rlw_release(r,a[i]); rlw_release(r,args[i]); rlw_release(r,kv[i]); }
    rlw_release(r,result); rlw_release(r,req); rlw_release(r,store); rlw_release(r,tx);
    rlw_release(r,names); rlw_release(r,db); rlw_release(r,open); rlw_release(r,factory);
    rlw_loop_free(loop);
    assert(!rlw_live(r));
    rlw_realm_free(r);
}

int main(int argc, char **argv)
{
    assert(argc==2);
    session(argv[1],1);
    session(argv[1],0);
    puts("idb: ok");
}
