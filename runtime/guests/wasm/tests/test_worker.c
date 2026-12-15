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
    rlw_call(r,post,worker,&value,1);
    rlw_set(r,value,"text",rlw_string(r,"changed",7));
    rlw_release(r,value); rlw_release(r,post);
    assert(rlw_worker_pump(r,worker,2000) && received==1);
    rlw_release(r,worker);
    assert(!rlw_live(r));
    rlw_realm_free(r);
    puts("worker: ok");
}
