#include "worker.h"
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define WORKER 0x574f524bu

typedef struct packet {
    struct packet *next;
    rlw_realm *realm;
    rlw_val value;
} packet;

typedef struct {
    packet *head, *tail;
} channel;

struct rlw_worker {
    pthread_t thread;
    pthread_mutex_t lock;
    pthread_cond_t ready;
    channel to_child, to_parent;
    int stop, started;
    char *url, *name;
    rlw_worker_init *init;
    void *user;
    rlw_realm *realm;
    rlw_loop *loop;
    rlw_val global;
};

rlw_realm *rlw_worker_realm(rlw_worker *w) { return w->realm; }
rlw_loop *rlw_worker_loop(rlw_worker *w) { return w->loop; }
rlw_val rlw_worker_global(rlw_worker *w) { return w->global; }

static void discard(packet *p)
{
    while (p) {
        packet *next = p->next;
        rlw_realm_free(p->realm);
        free(p);
        p = next;
    }
}

static int send_value(rlw_worker *w, channel *ch, rlw_realm *r, rlw_val value)
{
    packet *p = calloc(1,sizeof *p);
    if (!p)
        abort();
    p->realm = rlw_realm_new();
    if (!rlw_clone(p->realm,r,value,&p->value)) {
        discard(p);
        return 0;
    }
    pthread_mutex_lock(&w->lock);
    if (w->stop) {
        pthread_mutex_unlock(&w->lock);
        discard(p);
        return 0;
    }
    if (ch->tail)
        ch->tail->next = p;
    else
        ch->head = p;
    ch->tail = p;
    pthread_cond_broadcast(&w->ready);
    pthread_mutex_unlock(&w->lock);
    return 1;
}

int rlw_worker_send(rlw_worker *w, rlw_val message)
{
    return send_value(w,&w->to_parent,w->realm,message);
}

static rlw_worker *worker_ptr(rlw_realm *r, rlw_val obj)
{
    rlw_val h = rlw_get(r,obj,"\001worker");
    rlw_worker *w = rlw_host_ptr(r,h,WORKER);
    rlw_release(r,h);
    return w;
}

static rlw_val post(rlw_realm *r, void *data, rlw_val self, const rlw_val *args, unsigned n)
{
    rlw_worker *w = data ? data : worker_ptr(r,self);
    if (!w || !n || !send_value(w,data ? &w->to_parent : &w->to_child,r,args[0]))
        fprintf(stderr,"wasm: worker message cannot be cloned\n");
    return RLW_UNDEFINED;
}

static int pump(rlw_worker *w, channel *ch, rlw_realm *r, rlw_val self, uint64_t ms)
{
    struct timespec until;
    clock_gettime(CLOCK_REALTIME,&until);
    until.tv_sec += ms/1000;
    until.tv_nsec += (long)(ms%1000)*1000000;
    if (until.tv_nsec >= 1000000000) {
        until.tv_nsec -= 1000000000;
        until.tv_sec++;
    }
    pthread_mutex_lock(&w->lock);
    while (!ch->head && !w->stop && ms)
        if (pthread_cond_timedwait(&w->ready,&w->lock,&until))
            break;
    packet *p = ch->head;
    ch->head = ch->tail = NULL;
    int stopped = w->stop;
    pthread_mutex_unlock(&w->lock);
    if (stopped) {
        discard(p);
        return -1;
    }
    int received = p != NULL;
    for (packet *m = p; m; m = m->next) {
        rlw_val value;
        if (!rlw_clone(r,m->realm,m->value,&value))
            abort();
        rlw_val event = rlw_instance(r,"MessageEvent");
        rlw_set(r,event,"data",value);
        rlw_val fn = rlw_get(r,self,"onmessage");
        rlw_release(r,rlw_call(r,fn,self,&event,1));
        rlw_release(r,fn);
        rlw_release(r,event);
        rlw_run_microtasks(r);
    }
    discard(p);
    return received;
}

int rlw_worker_pump(rlw_realm *r, rlw_val worker, uint64_t ms)
{
    rlw_worker *w = worker_ptr(r,worker);
    if (!w)
        return 0;
    rlw_retain(r,worker);
    int rc = pump(w,&w->to_parent,r,worker,ms);
    rlw_release(r,worker);
    return rc > 0;
}

static void *worker_main(void *data)
{
    rlw_worker *w = data;
    w->realm = rlw_realm_new();
    w->loop = rlw_loop_new(w->realm,NULL,NULL);
    w->global = rlw_instance(w->realm,"DedicatedWorkerGlobalScope");
    rlw_set(w->realm,w->global,"postMessage",rlw_function(w->realm,post,w));
    rlw_set(w->realm,w->global,"name",rlw_string(w->realm,w->name,strlen(w->name)));
    if (w->init(w,w->url,w->name,w->user)) {
        rlw_run_microtasks(w->realm);
        while (pump(w,&w->to_child,w->realm,w->global,10) >= 0)
            rlw_loop_run_once(w->loop);
    } else {
        fprintf(stderr,"wasm: failed to initialize worker %s\n",w->url);
    }
    rlw_loop_free(w->loop);
    rlw_realm_free(w->realm);
    return NULL;
}

static void stop_worker(void *data)
{
    rlw_worker *w = data;
    pthread_mutex_lock(&w->lock);
    w->stop = 1;
    pthread_cond_broadcast(&w->ready);
    pthread_mutex_unlock(&w->lock);
    if (w->started)
        pthread_join(w->thread,NULL);
    discard(w->to_child.head);
    discard(w->to_parent.head);
    pthread_cond_destroy(&w->ready);
    pthread_mutex_destroy(&w->lock);
    free(w->name); free(w->url); free(w);
}

rlw_val rlw_worker_new(rlw_realm *r, const char *url, const char *name, rlw_worker_init *init, void *user)
{
    if (!init)
        return RLW_UNDEFINED;
    rlw_worker *w = calloc(1,sizeof *w);
    if (!w)
        abort();
    pthread_mutex_init(&w->lock,NULL);
    pthread_cond_init(&w->ready,NULL);
    w->init = init;
    w->user = user;
    w->url = strdup(url);
    w->name = strdup(name);
    if (!w->url || !w->name || pthread_create(&w->thread,NULL,worker_main,w)) {
        stop_worker(w);
        return RLW_UNDEFINED;
    }
    w->started = 1;
    rlw_val obj = rlw_instance(r,"Worker");
    rlw_set(r,obj,"\001worker",rlw_host(r,WORKER,w,stop_worker));
    rlw_set(r,obj,"postMessage",rlw_function(r,post,NULL));
    return obj;
}
