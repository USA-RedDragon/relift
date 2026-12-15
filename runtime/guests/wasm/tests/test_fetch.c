#include "fetch.h"
#include <assert.h>
#include <string.h>
#include <stdio.h>

static rlw_val call(rlw_realm *r, rlw_val self, const char *name, rlw_val *args, unsigned n)
{
    rlw_val fn = rlw_get(r,self,name);
    assert(rlw_kind(r,fn)==RLW_K_FUNCTION);
    rlw_val result = rlw_call(r,fn,self,args,n);
    rlw_release(r,fn);
    return result;
}

static rlw_val socket_event(rlw_realm *r, void *data, rlw_val self, const rlw_val *args, unsigned n)
{
    int *events = data;
    assert(n==1);
    if (*events==0) {
        rlw_val msg=rlw_string(r,"KTLX",4);
        call(r,self,"send",&msg,1);
        rlw_release(r,msg);
    } else if (*events==1) {
        rlw_val msg=rlw_get(r,args[0],"data");
        assert(rlw_str(r,msg,NULL) && !strcmp(rlw_str(r,msg,NULL),"KTLX"));
        rlw_release(r,msg);
    } else {
        rlw_val code=rlw_get(r,args[0],"code");
        assert(rlw_num(r,code)==1000);
        rlw_release(r,code);
    }
    ++*events;
    return RLW_UNDEFINED;
}

static void check(const char *ca, const char *url, int success)
{
    rlw_realm *r = rlw_realm_new();
    rlw_loop *loop = rlw_loop_new(r,NULL,NULL);
    rlw_val global = rlw_object(r);
    rlw_val nav=rlw_object(r);
    rlw_set(r,nav,"userAgent",rlw_string(r,"app/1",5));
    rlw_set(r,global,"navigator",nav);
    rlw_fetch_attach(loop,global,ca);
    if (success==1) {
        char endpoint[256];

        snprintf(endpoint,sizeof endpoint,"wss%ssocket",url+5);
        rlw_val address=rlw_string(r,endpoint,strlen(endpoint));
        rlw_val socket=call(r,global,"WebSocket",&address,1);
        assert(rlw_instanceof(r,socket,"WebSocket"));
        int events=0;
        rlw_set(r,socket,"onopen",rlw_function(r,socket_event,&events));
        rlw_set(r,socket,"onmessage",rlw_function(r,socket_event,&events));
        rlw_set(r,socket,"onclose",rlw_function(r,socket_event,&events));
        for (unsigned i=0;i<500 && events<3;i++) {
            rlw_loop_run_once(loop);
            rlw_loop_wait(loop,5);
        }
        assert(events==3);
        rlw_release(r,address); rlw_release(r,socket);
    }
    rlw_val params[] = {rlw_string(r,url,strlen(url)),rlw_object(r)};
    rlw_val headers = call(r,global,"Headers",NULL,0);
    rlw_val pair[] = {rlw_string(r,"X-Test",6),rlw_string(r,"local",5)};
    call(r,headers,"append",pair,2);
    rlw_set(r,params[1],"headers",headers);
    rlw_val controller = call(r,global,"AbortController",NULL,0);
    rlw_val signal = rlw_get(r,controller,"signal");
    assert(rlw_get(r,signal,"aborted")==RLW_FALSE);
    if (success<0) {
        call(r,controller,"abort",NULL,0);
        assert(rlw_get(r,signal,"aborted")==RLW_TRUE);
    }
    rlw_set(r,params[1],"signal",signal);
    rlw_release(r,controller);
    rlw_val req = call(r,global,"Request",params,2);
    rlw_val p = call(r,global,"fetch",&req,1);
    assert(rlw_kind(r,p)==RLW_K_PROMISE);
    if (rlw_promise_state(r,p)==RLW_PENDING) {
        assert(rlw_loop_wait(loop,5000));
        rlw_loop_run_once(loop);
    }
    if (success>0) {
        if (rlw_promise_state(r,p)==RLW_REJECTED) {
            rlw_val reason=rlw_promise_value(r,p), message=rlw_get(r,reason,"message");
            fprintf(stderr,"fetch rejected: %s\n",rlw_str(r,message,NULL));
        }
        assert(rlw_promise_state(r,p)==RLW_FULFILLED);
        rlw_val response=rlw_promise_value(r,p), status=rlw_get(r,response,"status");
        assert(rlw_num(r,status)==200);
        rlw_val location=rlw_get(r,response,"url");
        assert(rlw_str(r,location,NULL) && !strcmp(rlw_str(r,location,NULL),url));
        rlw_release(r,location);
        rlw_val received=rlw_get(r,response,"headers"), iter=call(r,received,"entries",NULL,0);
        int seen=0;
        for (;;) {
            rlw_val item=call(r,iter,"next",NULL,0);
            if (rlw_get(r,item,"done")==RLW_TRUE) {
                rlw_release(r,item);
                break;
            }
            rlw_val kv=rlw_get(r,item,"value"), key=rlw_index(r,kv,0), val=rlw_index(r,kv,1);
            assert(rlw_kind(r,kv)==RLW_K_ARRAY && rlw_length(r,kv)==2);
            assert(strcmp(rlw_str(r,key,NULL),"set-cookie"));
            if (!strcmp(rlw_str(r,key,NULL),"content-length")) {
                assert(!strcmp(rlw_str(r,val,NULL),"8"));
                seen++;
            }
            rlw_release(r,key); rlw_release(r,val); rlw_release(r,kv); rlw_release(r,item);
        }
        assert(seen==1);
        rlw_release(r,received); rlw_release(r,iter);
        if (success==1) {
            rlw_val body=call(r,response,"text",NULL,0), text=rlw_promise_value(r,body);
            assert(!strcmp(rlw_str(r,text,NULL),"verified"));
            rlw_release(r,text); rlw_release(r,body);
        } else {
            rlw_val stream=rlw_get(r,response,"body"), reader=call(r,stream,"getReader",NULL,0);
            assert(rlw_get(r,stream,"locked")==RLW_TRUE);
            for (int i=0;i<2;i++) {
                rlw_val p_read=call(r,reader,"read",NULL,0), item=rlw_promise_value(r,p_read);
                assert(rlw_get(r,item,"done")==rlw_bool(i));
                if (!i) {
                    rlw_val chunk=rlw_get(r,item,"value");
                    size_t size;
                    uint8_t *ptr=rlw_bytes(r,chunk,&size);
                    assert(rlw_instanceof(r,chunk,"Uint8Array") && size==8 && !memcmp(ptr,"\0\xff" "binary",8));
                    rlw_release(r,chunk);
                }
                rlw_release(r,item); rlw_release(r,p_read);
            }
            call(r,reader,"releaseLock",NULL,0);
            assert(rlw_get(r,stream,"locked")==RLW_FALSE);
            rlw_release(r,reader); rlw_release(r,stream);
        }
        rlw_release(r,status); rlw_release(r,response);
    } else {
        assert(rlw_promise_state(r,p)==RLW_REJECTED);
    }
    rlw_release(r,req); rlw_release(r,p); rlw_release(r,global);
    for (int i=0;i<2;i++) { rlw_release(r,params[i]); rlw_release(r,pair[i]); }
    rlw_loop_free(loop);
    assert(!rlw_live(r));
    rlw_realm_free(r);
}

int main(int argc, char **argv)
{
    assert(argc==4);
    check(argv[1],argv[2],1);
    char binary[256];
    snprintf(binary,sizeof binary,"%sbinary",argv[2]);
    check(argv[1],binary,2);
    check(argv[1],argv[2],-1);
    check(argv[1],argv[3],0);
    check("",argv[2],0);
    check(NULL,argv[2],0);
    check(argv[1],"file:///etc/hosts",0);
    puts("fetch: ok");
}