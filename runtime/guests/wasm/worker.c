#include "worker.h"
#include <relift/finish.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define WORKER 0x574f524bu

typedef struct packet {
    struct packet *next;
    rlw_realm *realm;
    rlw_val value, ports;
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

static int move_message(rlw_realm *to, rlw_realm *from, rlw_val value, rlw_val *copy,
                        rlw_val transfer, rlw_val *ports, rlw_val sender);

static void dispatch_message(rlw_realm *r, rlw_val self, rlw_val fn, packet *m)
{
    rlw_val value, ports;
    if (!move_message(r, m->realm, m->value, &value, m->ports, &ports, RLW_UNDEFINED))
        rl_stop("wasm", "WebAssembly cannot transfer a worker message to its destination realm");
    rlw_val event = rlw_instance(r, "MessageEvent");
    rlw_set(r, event, "data", value);
    rlw_set(r, event, "ports", ports);
    rlw_release(r, rlw_call(r, fn, self, &event, 1));
    rlw_release(r, event);
    rlw_run_microtasks(r);
}

static int send_value(rlw_worker *w, channel *ch, rlw_realm *r, rlw_val value, rlw_val transfer)
{
    packet *p = calloc(1,sizeof *p);
    if (!p)
        rl_stop("wasm", "WebAssembly cannot allocate a worker message");
    p->realm = rlw_realm_new();
    if (!move_message(p->realm,r,value,&p->value,transfer,&p->ports,RLW_UNDEFINED)) {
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
    return send_value(w,&w->to_parent,w->realm,message,RLW_UNDEFINED);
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
    if (!w || !n || !send_value(w,data ? &w->to_parent : &w->to_child,r,args[0],n > 1 ? args[1] : RLW_UNDEFINED))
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
        rlw_val fn = rlw_get(r,self,"onmessage");
        dispatch_message(r, self, fn, m);
        rlw_release(r,fn);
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

static void poll_worker(rlw_realm *r, rlw_val worker)
{
    if (rlw_has(r, worker, "onmessage"))
        rlw_worker_pump(r, worker, 0);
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
        rl_stop("wasm", "WebAssembly cannot allocate a worker");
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
    rlw_watch(r, obj, poll_worker);
    return obj;
}
#define PORT 0x504f5254u

/* Only serialized packets cross realms. Each endpoint owns one side, even
 * while in transit. A sender never dereferences a handle in another realm. */
typedef struct {
    pthread_mutex_t lock;
    channel inbox[2];
    int open[2];
} pipe_pair;

typedef struct {
    pipe_pair *pair;
    unsigned side;
    rlw_val self;
    int started;
} endpoint;

static endpoint *port_ptr(rlw_realm *r, rlw_val obj)
{
    rlw_val h = rlw_get(r,obj,"\001port");
    endpoint *p = rlw_host_ptr(r,h,PORT);
    rlw_release(r,h);
    return p && p->self == obj ? p : NULL;
}

static void disconnect(endpoint *p)
{
    if (!p || !p->pair)
        return;
    pipe_pair *pair = p->pair;
    p->pair = NULL;
    pthread_mutex_lock(&pair->lock);
    pair->open[p->side] = 0;
    packet *messages = pair->inbox[p->side].head;
    pair->inbox[p->side] = (channel){0};
    int last = !pair->open[1 - p->side];
    pthread_mutex_unlock(&pair->lock);
    discard(messages);
    if (last) {
        pthread_mutex_destroy(&pair->lock);
        free(pair);
    }
}

static void drop_port(void *data)
{
    disconnect(data);
    free(data);
}

static rlw_val close_port(rlw_realm *r, void *data, rlw_val self, const rlw_val *a, unsigned n)
{
    (void)data; (void)a; (void)n;
    disconnect(port_ptr(r,self));
    return RLW_UNDEFINED;
}

static rlw_val start_port(rlw_realm *r, void *data, rlw_val self, const rlw_val *a, unsigned n)
{
    (void)data; (void)a; (void)n;
    endpoint *p = port_ptr(r, self);
    if (p && p->pair)
        p->started = 1;
    return RLW_UNDEFINED;
}

static void poll_port(rlw_realm *r, rlw_val self)
{
    endpoint *p = port_ptr(r, self);
    if (!p || !p->pair)
        return;
    rlw_val fn = rlw_get(r, self, "onmessage");
    int handler = rlw_kind(r, fn) == RLW_K_FUNCTION;
    if (handler)
        p->started = 1;
    if (p->started) {
        pipe_pair *pair = p->pair;
        pthread_mutex_lock(&pair->lock);
        channel *in = &pair->inbox[p->side];
        packet *msg = in->head;
        if (msg) {
            in->head = msg->next;
            if (!in->head)
                in->tail = NULL;
            msg->next = NULL;
        }
        pthread_mutex_unlock(&pair->lock);
        if (msg) {
            if (handler)
                dispatch_message(r, self, fn, msg);
            discard(msg);
        }
    }
    rlw_release(r, fn);
}

static rlw_val port_post(rlw_realm *r, void *data, rlw_val self, const rlw_val *a, unsigned n)
{
    (void)data;
    endpoint *p = port_ptr(r,self);
    if (!p || !p->pair || !n)
        return RLW_UNDEFINED;
    packet *msg = calloc(1,sizeof *msg);
    if (!msg)
        rl_stop("wasm", "WebAssembly cannot allocate a message port packet");
    msg->realm = rlw_realm_new();
    if (!move_message(msg->realm,r,a[0],&msg->value,n > 1 ? a[1] : RLW_UNDEFINED,&msg->ports,self)) {
        discard(msg);
        fprintf(stderr,"wasm: port message cannot be cloned\n");
        return RLW_UNDEFINED;
    }
    pipe_pair *pair = p->pair;
    pthread_mutex_lock(&pair->lock);
    unsigned other = 1 - p->side;
    if (pair->open[other]) {
        channel *in = &pair->inbox[other];
        if (in->tail)
            in->tail->next = msg;
        else
            in->head = msg;
        in->tail = msg;
        msg = NULL;
    }
    pthread_mutex_unlock(&pair->lock);
    discard(msg);
    return RLW_UNDEFINED;
}

static rlw_val new_port(rlw_realm *r, pipe_pair *pair, unsigned side)
{
    rlw_val port = rlw_instance(r,"MessagePort");
    endpoint *p = malloc(sizeof *p);
    if (!p)
        rl_stop("wasm", "WebAssembly cannot allocate a message port endpoint");
    *p = (endpoint){pair, side, port, 0};
    rlw_set(r,port,"\001port",rlw_host(r,PORT,p,drop_port));
    rlw_set(r,port,"postMessage",rlw_function(r,port_post,NULL));
    rlw_set(r,port,"start",rlw_function(r,start_port,NULL));
    rlw_set(r,port,"close",rlw_function(r,close_port,NULL));
    rlw_watch(r, port, poll_port);
    return port;
}

static int move_message(rlw_realm *to, rlw_realm *from, rlw_val value, rlw_val *copy,
                        rlw_val transfer, rlw_val *ports, rlw_val sender)
{
    uint32_t count = rlw_length(from, transfer);
    *ports = rlw_array(to);
    rlw_val destinations = rlw_array(to);
    for (uint32_t i = 0; i < count; i++) {
        rlw_val src = rlw_index(from, transfer, i);
        endpoint *p = port_ptr(from, src);
        rlw_val dst = RLW_UNDEFINED;
        if (p && p->pair && src != sender) {
            dst = new_port(to, NULL, p->side);
            rlw_push(to,*ports,rlw_retain(to,dst));
        } else if (rlw_instanceof(from,src,"ArrayBuffer") && rlw_has(from,src,"\001data")) {
            size_t len;
            if (rlw_bytes(from,src,&len) && !rlw_clone(to,from,src,&dst))
                dst = RLW_UNDEFINED;
        }
        rlw_release(from, src);
        if (!dst) {
            rlw_release(to,destinations);
            return 0;
        }
        rlw_push(to,destinations,dst);
    }
    /* Commit detachment only once the entire graph and transfer list validate. */
    if (!rlw_clone_mapped(to, from, value, copy, transfer, destinations)) {
        rlw_release(to,destinations);
        return 0;
    }
    for (uint32_t i = 0; i < count; i++) {
        rlw_val src = rlw_index(from, transfer, i), dst = rlw_index(to, destinations, i);
        endpoint *p = port_ptr(from, src);
        if (p) {
            port_ptr(to, dst)->pair = p->pair;
            p->pair = NULL;
        } else {
            rlw_set(from,src,"\001data",RLW_UNDEFINED);
            rlw_set(from,src,"byteLength",rlw_number(from,0));
        }
        rlw_release(from, src);
        rlw_release(to, dst);
    }
    rlw_release(to,destinations);
    return 1;
}

rlw_val rlw_message_channel(rlw_loop *loop)
{
    if (!loop)
        return RLW_UNDEFINED;
    rlw_realm *r = rlw_loop_realm(loop);
    pipe_pair *pipe = calloc(1, sizeof *pipe);
    if (!pipe || pthread_mutex_init(&pipe->lock, NULL))
        rl_stop("wasm", "WebAssembly cannot initialize a message channel");
    pipe->open[0] = pipe->open[1] = 1;
    rlw_val pair = rlw_instance(r,"MessageChannel");
    rlw_set(r, pair, "port1", new_port(r, pipe, 0));
    rlw_set(r, pair, "port2", new_port(r, pipe, 1));
    return pair;
}
