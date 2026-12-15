#include "worker.h"
#include <assert.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>

static pthread_t parent;
static unsigned received;

static rlw_val dispatch(rlw_realm *r, void *data, rlw_val self, const rlw_val *a, unsigned n)
{
    (void)self;
    assert(n==1);
    rlw_val obj = rlw_get(r,a[0],"data");
    rlw_val msg = rlw_get(r,obj,"text");
    assert(!strcmp(rlw_str(r,msg,NULL),"ping"));
    rlw_val view=rlw_get(r,obj,"view"), backing=rlw_get(r,view,"buffer"), alias=rlw_get(r,obj,"buffer");
    size_t len;
    uint8_t *bytes=rlw_bytes(r,view,&len);
    assert(alias==backing && bytes && len==2 && bytes[0]==19 && bytes[1]==42);
    rlw_val ports=rlw_get(r,a[0],"ports");
    assert(!rlw_length(r,ports));
    rlw_release(r,ports); rlw_release(r,view); rlw_release(r,backing); rlw_release(r,alias);
    if (data) {
        assert(!pthread_equal(parent,pthread_self()));
        rlw_worker_send(data,obj);
    } else {
        assert(pthread_equal(parent,pthread_self()));
        received++;
    }
    rlw_release(r,msg); rlw_release(r,obj);
    return RLW_UNDEFINED;
}

static int init(rlw_worker *w, const char *url, const char *name, void *user)
{
    (void)user;
    assert(!strcmp(url,"worker.js") && !strcmp(name,"test"));
    rlw_realm *r = rlw_worker_realm(w);
    rlw_set(r,rlw_worker_global(w),"onmessage",rlw_function(r,dispatch,w));
    return 1;
}

static unsigned replies;

static rlw_val got_reply(rlw_realm *r, void *data, rlw_val self, const rlw_val *a, unsigned n)
{
    (void)data; (void)self;
    assert(pthread_equal(parent,pthread_self()) && n==1);
    assert(rlw_get(r,a[0],"data")==RLW_TRUE);
    replies++;
    return RLW_UNDEFINED;
}

static rlw_val accept_port(rlw_realm *r, void *data, rlw_val self, const rlw_val *a, unsigned n)
{
    (void)self;
    assert(!pthread_equal(parent,pthread_self()) && n==1);
    rlw_val msg=rlw_get(r,a[0],"data"), port=rlw_get(r,msg,"endpoint");
    assert(rlw_instanceof(r,port,"MessagePort"));
    rlw_val post=rlw_get(r,port,"postMessage"), value=RLW_TRUE;
    rlw_call(r,post,port,&value,1);
    rlw_release(r,post); rlw_release(r,port); rlw_release(r,msg);
    assert(rlw_worker_send(data,RLW_TRUE));
    return RLW_UNDEFINED;
}

static int boot_port(rlw_worker *w, const char *url, const char *name, void *user)
{
    (void)url; (void)name; (void)user;
    rlw_realm *r=rlw_worker_realm(w);
    rlw_set(r,rlw_worker_global(w),"onmessage",rlw_function(r,accept_port,w));
    return 1;
}

static void transfer_port(rlw_realm *r)
{
    rlw_loop *loop=rlw_loop_new(r,NULL,NULL);
    rlw_val worker=rlw_worker_new(r,"port.js","test",boot_port,NULL);
    rlw_val pair=rlw_message_channel(loop), first=rlw_get(r,pair,"port1"), second=rlw_get(r,pair,"port2");
    rlw_val args[]={rlw_object(r),rlw_array(r)}, post=rlw_get(r,worker,"postMessage");
    rlw_set(r,args[0],"endpoint",rlw_retain(r,first));
    rlw_push(r,args[1],rlw_retain(r,first));
    rlw_call(r,post,worker,args,2);
    rlw_val detached=rlw_get(r,first,"postMessage"), bad=RLW_FALSE;
    rlw_call(r,detached,first,&bad,1);
    assert(rlw_worker_pump(r,worker,2000));
    rlw_loop_run_once(loop);
    assert(!replies);
    rlw_set(r,second,"onmessage",rlw_function(r,got_reply,NULL));
    rlw_loop_run_once(loop);
    assert(replies==1);
    rlw_val channel=rlw_message_channel(loop), source=rlw_get(r,channel,"port1"), sink=rlw_get(r,channel,"port2");
    rlw_val start=rlw_get(r,sink,"start"), send=rlw_get(r,source,"postMessage"), val=RLW_TRUE;
    assert(rlw_kind(r,start)==RLW_K_FUNCTION);
    rlw_call(r,send,source,&val,1);
    rlw_call(r,start,sink,NULL,0);
    rlw_loop_run_once(loop);
    rlw_set(r,sink,"onmessage",rlw_function(r,got_reply,NULL));
    rlw_loop_run_once(loop);
    assert(replies==1);
    rlw_call(r,send,source,&val,1);
    rlw_loop_run_once(loop);
    assert(replies==2);
    rlw_release(r,start); rlw_release(r,send); rlw_release(r,source); rlw_release(r,sink); rlw_release(r,channel);
    rlw_release(r,detached); rlw_release(r,post); rlw_release(r,args[0]); rlw_release(r,args[1]);
    rlw_release(r,worker); rlw_release(r,first); rlw_release(r,second); rlw_release(r,pair);
    rlw_loop_free(loop);
    assert(!rlw_live(r));
}

int main(void)
{
    parent=pthread_self();
    rlw_realm *r=rlw_realm_new();
    rlw_val worker=rlw_worker_new(r,"worker.js","test",init,NULL);
    assert(rlw_instanceof(r,worker,"Worker"));
    rlw_set(r,worker,"onmessage",rlw_function(r,dispatch,NULL));
    rlw_val post = rlw_get(r,worker,"postMessage");
    rlw_val value = rlw_object(r);
    rlw_set(r,value,"text",rlw_string(r,"ping",4));
    rlw_val array=rlw_u8_copy(r,(uint8_t[]){0,19,42},3), backing=rlw_get(r,array,"buffer");
    rlw_set(r,value,"view",rlw_u8_view(r,backing,1,2));
    rlw_set(r,value,"buffer",rlw_retain(r,backing));
    rlw_val transfer=rlw_array(r);
    rlw_push(r,transfer,backing);
    rlw_call(r,post,worker,(rlw_val[]){value,transfer},2);
    size_t len;
    assert(!rlw_bytes(r,array,&len));
    rlw_release(r,array); rlw_release(r,transfer);
    rlw_set(r,value,"text",rlw_string(r,"changed",7));
    rlw_release(r,value); rlw_release(r,post);
    assert(rlw_worker_pump(r,worker,2000) && received==1);
    rlw_release(r,worker);
    assert(!rlw_live(r));
    transfer_port(r);
    rlw_realm_free(r);
    puts("worker: ok");
}