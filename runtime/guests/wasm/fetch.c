#include "fetch.h"
#include <relift/finish.h>
#include <curl/curl.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define SIGNAL 0x5349474eu
#define HEADERS 0x48445253u
#define BODY_LIMIT (128u*1024u*1024u)

typedef struct {
    rlw_loop *loop;
    char *bundle, *agent;
} fetch_config;

typedef struct {
    struct curl_slist *items;
} headers;

typedef struct {
    rlw_ticket *ticket;
    pthread_t thread;
    int started;
    atomic_int stop;
    atomic_int *aborted;
    rlw_val signal;
    rlw_val resolve,reject;
    char *url,*bundle,*bytes,*agent;
    size_t size,capacity;
    long status;
    CURLcode error;
    CURL *easy;
    struct curl_slist *headers;
} transfer;

static pthread_once_t init = PTHREAD_ONCE_INIT;
static CURLcode init_status;
static void initialize(void) { init_status = curl_global_init(CURL_GLOBAL_DEFAULT); }

static char *host_bundle(const char *path)
{
    const char *locations[] = {"/etc/ssl/certs/ca-certificates.crt","/etc/ssl/cert.pem",
        "/etc/pki/tls/certs/ca-bundle.crt","/etc/ca-certificates/extracted/tls-ca-bundle.pem",NULL};
    if (path)
        return *path ? strdup(path) : NULL;
    for (unsigned i=0;locations[i];i++) {
        FILE *f = fopen(locations[i],"rb");
        if (f) {
            fclose(f);
            return strdup(locations[i]);
        }
    }
    return NULL;
}

static void free_headers(void *data)
{
    headers *h = data;
    curl_slist_free_all(h->items);
    free(h);
}

static headers *header_list(rlw_realm *r, rlw_val obj)
{
    rlw_val native = rlw_get(r,obj,"\001headers");
    headers *h = rlw_host_ptr(r,native,HEADERS);
    rlw_release(r,native);
    return h;
}

static const char *clean(rlw_realm *r, rlw_val v)
{
    size_t len;
    const char *s = rlw_str(r,v,&len);
    return s && strlen(s)==len && !strpbrk(s,"\r\n") ? s : NULL;
}

static rlw_val append_header(rlw_realm *r, void *data, rlw_val self, const rlw_val *a, unsigned n)
{
    (void)data;
    headers *h = header_list(r,self);
    const char *key = n>=2 ? clean(r,a[0]) : NULL, *value = n>=2 ? clean(r,a[1]) : NULL;
    if (!h || !key || !*key || strspn(key,"abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-")!=strlen(key) || !value)
        return RLW_UNDEFINED;
    size_t size = strlen(key)+strlen(value)+3;
    char *line = malloc(size);
    if (!line)
        rl_stop("wasm", "WebAssembly cannot allocate an HTTP header line");
    snprintf(line,size,"%s: %s",key,value);
    struct curl_slist *next = curl_slist_append(h->items,line);
    if (!next)
        rl_stop("wasm", "WebAssembly cannot append an HTTP header");
    h->items = next;
    free(line);
    return RLW_UNDEFINED;
}

static rlw_val make_headers(rlw_realm *r, void *data, rlw_val self, const rlw_val *a, unsigned n)
{
    (void)data; (void)self; (void)a; (void)n;
    rlw_val obj = rlw_instance(r,"Headers");
    headers *h = calloc(1,sizeof *h);
    if (!h)
        rl_stop("wasm", "WebAssembly cannot allocate HTTP headers");
    rlw_set(r,obj,"\001headers",rlw_host(r,HEADERS,h,free_headers));
    rlw_set(r,obj,"append",rlw_function(r,append_header,NULL));
    return obj;
}

static rlw_val make_request(rlw_realm *r, void *data, rlw_val self, const rlw_val *a, unsigned n)
{
    (void)data; (void)self;
    if (!n || !clean(r,a[0]))
        return RLW_UNDEFINED;
    rlw_val obj = rlw_instance(r,"Request");
    rlw_set(r,obj,"url",rlw_retain(r,a[0]));
    if (n>1) {
        rlw_set(r,obj,"headers",rlw_get(r,a[1],"headers"));
        rlw_set(r,obj,"method",rlw_get(r,a[1],"method"));
        rlw_set(r,obj,"signal",rlw_get(r,a[1],"signal"));
    }
    return obj;
}

static size_t receive(char *ptr, size_t size, size_t n, void *data)
{
    transfer *t = data;
    if (!size || n > (BODY_LIMIT-t->size)/size)
        return 0;
    size_t len = size*n;
    if (t->size+len>t->capacity) {
        size_t capacity = t->capacity ? t->capacity : 16384;
        while (capacity<t->size+len)
            capacity *= 2;
        char *p = realloc(t->bytes,capacity);
        if (!p)
            return 0;
        t->bytes = p;
        t->capacity = capacity;
    }
    if (len)
        memcpy(t->bytes+t->size,ptr,len);
    t->size += len;
    return len;
}

static int cancelled(void *data, curl_off_t total, curl_off_t received, curl_off_t up, curl_off_t sent)
{
    (void)total; (void)received; (void)up; (void)sent;
    transfer *t = data;
    return atomic_load(&t->stop) || (t->aborted && atomic_load(t->aborted));
}

static void *perform(void *data)
{
    transfer *t = data;
    CURL *h = curl_easy_init();
    t->error = CURLE_FAILED_INIT;
    if (h) {
#define SET(opt,val) do { t->error = curl_easy_setopt(h,CURLOPT_##opt,val); if (t->error) goto done; } while (0)
        SET(URL,t->url);
        SET(PROTOCOLS_STR,"https");
        SET(REDIR_PROTOCOLS_STR,"https");
        SET(SSL_VERIFYPEER,1L);
        SET(SSL_VERIFYHOST,2L);
        SET(CAINFO,t->bundle);
        SET(CAPATH,NULL);
        SET(NOSIGNAL,1L);
        SET(TIMEOUT,30L);
        SET(CONNECTTIMEOUT,10L);
        SET(USERAGENT,t->agent);
        SET(HTTPHEADER,t->headers);
        SET(WRITEFUNCTION,receive);
        SET(WRITEDATA,t);
        SET(NOPROGRESS,0L);
        SET(XFERINFOFUNCTION,cancelled);
        SET(XFERINFODATA,t);
#undef SET
        t->error = curl_easy_perform(h);
        if (!t->error)
            t->error = curl_easy_getinfo(h,CURLINFO_RESPONSE_CODE,&t->status);
    done:
        t->easy = h;
    }
    rlw_loop_signal(t->ticket);
    return NULL;
}

static void release_transfer(rlw_realm *r, void *data)
{
    transfer *t = data;
    atomic_store(&t->stop,1);
    if (t->started)
        pthread_join(t->thread,NULL);
    rlw_release(r,t->signal);
    rlw_release(r,t->resolve); rlw_release(r,t->reject);
    if (t->easy)
        curl_easy_cleanup(t->easy);
    curl_slist_free_all(t->headers);
    free(t->bytes); free(t->url); free(t->bundle); free(t->agent); free(t);
}

static rlw_val response_text(rlw_realm *r, void *data, rlw_val self, const rlw_val *a, unsigned n)
{
    (void)data; (void)a; (void)n;
    rlw_val bytes = rlw_get(r,self,"\001bytes");
    rlw_val p = rlw_resolved(r,bytes);
    rlw_release(r,bytes);
    return p;
}

static rlw_val next_header(rlw_realm *r, void *data, rlw_val self, const rlw_val *a, unsigned n)
{
    (void)data; (void)a; (void)n;
    rlw_val pairs = rlw_get(r,self,"\001pairs"), index = rlw_get(r,self,"\001next");
    double i = rlw_num(r,index);
    rlw_val item = rlw_object(r);
    int more = i >= 0 && i < rlw_length(r,pairs);
    rlw_set(r,item,"done",rlw_bool(!more));
    if (more) {
        rlw_set(r,item,"value",rlw_index(r,pairs,(uint32_t)i));
        rlw_set(r,self,"\001next",rlw_number(r,i+1));
    }
    rlw_release(r,index);
    rlw_release(r,pairs);
    return item;
}

static rlw_val entries(rlw_realm *r, void *data, rlw_val self, const rlw_val *a, unsigned n)
{
    (void)data; (void)a; (void)n;
    rlw_val iter = rlw_object(r);
    rlw_set(r,iter,"\001pairs",rlw_get(r,self,"\001pairs"));
    rlw_set(r,iter,"\001next",rlw_number(r,0));
    rlw_set(r,iter,"next",rlw_function(r,next_header,NULL));
    return iter;
}

static rlw_val response_headers(rlw_realm *r, CURL *easy)
{
    rlw_val obj = rlw_instance(r,"Headers"), pairs = rlw_array(r);
    struct curl_header *h = NULL;
    while ((h = curl_easy_nextheader(easy,CURLH_HEADER,-1,h))) {
        if (curl_strequal(h->name,"set-cookie") || curl_strequal(h->name,"set-cookie2"))
            continue;
        char *key = strdup(h->name);
        if (!key)
            rl_stop("wasm", "WebAssembly cannot copy an HTTP header name");
        for (char *p = key; *p; ++p)
            if (*p >= 'A' && *p <= 'Z')
                *p += 'a' - 'A';
        rlw_val pair = rlw_array(r);
        rlw_push(r,pair,rlw_string(r,key,strlen(key)));
        rlw_push(r,pair,rlw_string(r,h->value,strlen(h->value)));
        rlw_push(r,pairs,pair);
        free(key);
    }
    rlw_set(r,obj,"\001pairs",pairs);
    rlw_set(r,obj,"entries",rlw_function(r,entries,NULL));
    return obj;
}

/* The transport currently buffers a bounded body before resolving fetch.
 * Deliver that body as one binary chunk; readers share its consumed state. */
static rlw_val read_chunk(rlw_realm *r, void *data, rlw_val self, const rlw_val *a, unsigned n)
{
    (void)data; (void)a; (void)n;
    rlw_val stream = rlw_get(r,self,"\001stream"), bytes = rlw_get(r,stream,"\001bytes");
    size_t len = 0;
    const char *ptr = rlw_str(r,bytes,&len);
    rlw_val item = rlw_object(r);
    rlw_set(r,item,"done",rlw_bool(!ptr || !len));
    if (ptr && len)
        rlw_set(r,item,"value",rlw_u8_copy(r,(const uint8_t *)ptr,len));
    rlw_set(r,stream,"\001bytes",RLW_UNDEFINED);
    rlw_val p = rlw_resolved(r,item);
    rlw_release(r,item);
    rlw_release(r,bytes);
    rlw_release(r,stream);
    return p;
}

static rlw_val release_reader(rlw_realm *r, void *data, rlw_val self, const rlw_val *a, unsigned n)
{
    (void)data; (void)a; (void)n;
    rlw_val stream = rlw_get(r,self,"\001stream");
    rlw_set(r,stream,"locked",RLW_FALSE);
    rlw_set(r,self,"\001stream",RLW_UNDEFINED);
    rlw_release(r,stream);
    return RLW_UNDEFINED;
}

static rlw_val get_reader(rlw_realm *r, void *data, rlw_val self, const rlw_val *a, unsigned n)
{
    (void)data; (void)a; (void)n;
    if (rlw_get(r,self,"locked")==RLW_TRUE)
        return RLW_UNDEFINED;
    rlw_set(r,self,"locked",RLW_TRUE);
    rlw_val reader = rlw_instance(r,"ReadableStreamDefaultReader");
    rlw_set(r,reader,"\001stream",rlw_retain(r,self));
    rlw_set(r,reader,"read",rlw_function(r,read_chunk,NULL));
    rlw_set(r,reader,"releaseLock",rlw_function(r,release_reader,NULL));
    return reader;
}

static rlw_val complete(rlw_realm *r, void *data, rlw_val self, const rlw_val *a, unsigned n)
{
    (void)self; (void)a; (void)n;
    transfer *t = data;
    rlw_val obj;
    if (t->aborted && atomic_load(t->aborted))
        t->error = CURLE_ABORTED_BY_CALLBACK;
    if (!t->error) {
        obj = rlw_instance(r,"Response");
        rlw_set(r,obj,"url",rlw_string(r,t->url,strlen(t->url)));
        rlw_set(r,obj,"headers",response_headers(r,t->easy));
        rlw_set(r,obj,"status",rlw_number(r,t->status));
        rlw_set(r,obj,"ok",rlw_bool(t->status>=200 && t->status<300));
        rlw_set(r,obj,"\001bytes",rlw_string(r,t->bytes ? t->bytes : "",t->size));
        rlw_set(r,obj,"text",rlw_function(r,response_text,NULL));
        rlw_val stream = rlw_instance(r,"ReadableStream");
        rlw_set(r,stream,"locked",RLW_FALSE);
        rlw_set(r,stream,"\001bytes",rlw_get(r,obj,"\001bytes"));
        rlw_set(r,stream,"getReader",rlw_function(r,get_reader,NULL));
        rlw_set(r,obj,"body",stream);
    } else {
        const char *s = curl_easy_strerror(t->error);
        obj = rlw_instance(r,"TypeError");
        rlw_set(r,obj,"message",rlw_string(r,s,strlen(s)));
    }
    rlw_release(r,rlw_call(r,t->error ? t->reject : t->resolve,RLW_UNDEFINED,&obj,1));
    rlw_release(r,obj);
    return RLW_UNDEFINED;
}

static rlw_val fetch(rlw_realm *r, void *data, rlw_val self, const rlw_val *a, unsigned n)
{
    (void)self;
    fetch_config *config = data;
    transfer *t = calloc(1,sizeof *t);
    if (!t)
        rl_stop("wasm", "WebAssembly cannot allocate a fetch transfer");
    atomic_init(&t->stop,0);
    rlw_val p = rlw_promise(r,&t->resolve,&t->reject);
    rlw_val req = n ? a[0] : RLW_UNDEFINED;
    rlw_val url = rlw_kind(r,req)==RLW_K_STRING ? rlw_retain(r,req) : rlw_get(r,req,"url");
    rlw_val method = rlw_get(r,req,"method"), list = rlw_get(r,req,"headers");
    const char *s = clean(r,url);
    const char *verb = clean(r,method);
    if (s && (method==RLW_UNDEFINED || (verb && !strcmp(verb,"GET"))))
        t->url = strdup(s);
    if (config->agent)
        t->agent = strdup(config->agent);
    if (config->bundle)
        t->bundle = strdup(config->bundle);
    headers *h = header_list(r,list);
    for (struct curl_slist *i=h ? h->items : NULL;i;i=i->next) {
        t->headers = curl_slist_append(t->headers,i->data);
        if (!t->headers)
            rl_stop("wasm", "WebAssembly cannot copy request headers");
    }
    rlw_release(r,url); rlw_release(r,method); rlw_release(r,list);
    rlw_val fn = rlw_function_owning(r,complete,t,release_transfer);
    t->ticket = rlw_loop_defer(config->loop,fn);
    rlw_release(r,fn);
    rlw_val signal = rlw_get(r,req,"signal");
    t->signal = rlw_get(r,signal,"\001aborted");
    rlw_release(r,signal);
    t->aborted = rlw_host_ptr(r,t->signal,SIGNAL);
    if (!t->url || !t->bundle || init_status || (t->aborted && atomic_load(t->aborted)) || pthread_create(&t->thread,NULL,perform,t)) {
        t->error = CURLE_FAILED_INIT;
        rlw_loop_signal(t->ticket);
    } else {
        t->started = 1;
    }
    return p;
}

static rlw_val abort_request(rlw_realm *r, void *data, rlw_val self, const rlw_val *a, unsigned n)
{
    (void)data;
    rlw_val signal = rlw_get(r,self,"signal"), ptr = rlw_get(r,signal,"\001aborted");
    atomic_int *aborted = rlw_host_ptr(r,ptr,SIGNAL);
    if (aborted && !atomic_exchange(aborted,1)) {
        rlw_set(r,signal,"aborted",RLW_TRUE);
        if (n)
            rlw_set(r,signal,"reason",rlw_retain(r,a[0]));
    }
    rlw_release(r,ptr); rlw_release(r,signal);
    return RLW_UNDEFINED;
}

static rlw_val controller(rlw_realm *r, void *data, rlw_val self, const rlw_val *a, unsigned n)
{
    (void)data; (void)self; (void)a; (void)n;
    atomic_int *aborted = malloc(sizeof *aborted);
    if (!aborted)
        rl_stop("wasm", "WebAssembly cannot allocate an abort signal");
    atomic_init(aborted,0);
    rlw_val obj = rlw_instance(r,"AbortController"), signal = rlw_instance(r,"AbortSignal");
    rlw_set(r,signal,"\001aborted",rlw_host(r,SIGNAL,aborted,free));
    rlw_set(r,signal,"aborted",RLW_FALSE);
    rlw_set(r,obj,"signal",signal);
    rlw_set(r,obj,"abort",rlw_function(r,abort_request,NULL));
    return obj;
}

/* Drive connection setup and all IO on the owning realm's loop. The easy
 * handle must remain in its multi handle for the CONNECT_ONLY lifetime. */
#define WS_HOST 0x57534f43u
typedef struct outgoing {
    struct outgoing *next;
    size_t len, sent;
    int flags;
    uint8_t buf[];
} outgoing;

typedef struct {
    CURL *easy;
    CURLM *multi;
    int state, failed;
    outgoing *head, *tail;
    transfer input;
    size_t queued;
} socket_state;

static socket_state *socket_ptr(rlw_realm *r, rlw_val self)
{
    rlw_val host = rlw_get(r,self,"\001socket");
    socket_state *s = rlw_host_ptr(r,host,WS_HOST);
    rlw_release(r,host);
    return s;
}

static void socket_drop(void *data)
{
    socket_state *s = data;
    if (s->easy && s->multi)
        curl_multi_remove_handle(s->multi,s->easy);
    if (s->easy)
        curl_easy_cleanup(s->easy);
    if (s->multi)
        curl_multi_cleanup(s->multi);
    while (s->head) {
        outgoing *msg = s->head;
        s->head = msg->next;
        free(msg);
    }
    free(s->input.bytes);
    free(s);
}

static void socket_event(rlw_realm *r, rlw_val self, const char *name, rlw_val event)
{
    rlw_val fn = rlw_get(r,self,name);
    if (rlw_kind(r,fn)==RLW_K_FUNCTION)
        rlw_release(r,rlw_call(r,fn,self,&event,1));
    rlw_release(r,fn);
    rlw_release(r,event);
}

static void socket_end(rlw_realm *r, rlw_val self, unsigned code)
{
    rlw_watch(r,self,NULL);
    rlw_set(r,self,"readyState",rlw_number(r,3));
    rlw_set(r,self,"\001socket",RLW_UNDEFINED);
    if (code==1006)
        socket_event(r,self,"onerror",rlw_instance(r,"Event"));
    rlw_val ev = rlw_instance(r,"CloseEvent");
    rlw_set(r,ev,"code",rlw_number(r,code));
    rlw_set(r,ev,"wasClean",rlw_bool(code==1000));
    rlw_set(r,ev,"reason",rlw_string(r,"",0));
    socket_event(r,self,"onclose",ev);
}

static rlw_val socket_send(rlw_realm *r, void *data, rlw_val self, const rlw_val *a, unsigned n)
{
    (void)data;
    socket_state *s = socket_ptr(r,self);
    if (!s || s->state!=1 || !n)
        return RLW_UNDEFINED;
    size_t len;
    const void *ptr = rlw_str(r,a[0],&len);
    int flags = ptr ? CURLWS_TEXT : CURLWS_BINARY;
    if (!ptr)
        ptr = rlw_bytes(r,a[0],&len);
    if (!ptr || len>BODY_LIMIT-s->queued) {
        s->failed = 1;
        return RLW_UNDEFINED;
    }
    outgoing *msg = calloc(1,sizeof *msg+len);
    if (!msg)
        rl_stop("wasm", "WebAssembly cannot allocate an outgoing WebSocket message");
    memcpy(msg->buf,ptr,len);
    msg->flags = flags;
    msg->len = len;
    s->queued += len;
    if (s->tail)
        s->tail->next = msg;
    else
        s->head = msg;
    s->tail = msg;
    return RLW_UNDEFINED;
}

static rlw_val socket_close(rlw_realm *r, void *data, rlw_val self, const rlw_val *a, unsigned n)
{
    (void)data; (void)a; (void)n;
    socket_state *s = socket_ptr(r,self);
    if (s) {
        s->state = 2;
        rlw_set(r,self,"readyState",rlw_number(r,2));
    }
    return RLW_UNDEFINED;
}

static void socket_poll(rlw_realm *r, rlw_val self)
{
    socket_state *s = socket_ptr(r,self);
    if (!s || s->failed)
        return socket_end(r,self,1006);
    if (!s->state) {
        int running;
        if (curl_multi_perform(s->multi,&running)!=CURLM_OK)
            return socket_end(r,self,1006);
        int left;
        CURLMsg *result = curl_multi_info_read(s->multi,&left);
        if (!result)
            return;
        if (result->msg!=CURLMSG_DONE || result->data.result!=CURLE_OK)
            return socket_end(r,self,1006);
        s->state = 1;
        rlw_set(r,self,"readyState",rlw_number(r,1));
        socket_event(r,self,"onopen",rlw_instance(r,"Event"));
        return;
    }
    if (s->head) {
        outgoing *msg = s->head;
        size_t sent = 0;
        CURLcode rc = curl_ws_send(s->easy,msg->buf+msg->sent,msg->len-msg->sent,&sent,0,msg->flags);
        msg->sent += sent;
        if (rc==CURLE_AGAIN)
            return;
        if (rc)
            return socket_end(r,self,1006);
        if (msg->sent==msg->len) {
            s->queued -= msg->len;
            s->head = msg->next;
            if (!s->head)
                s->tail = NULL;
            free(msg);
        }
        return;
    }
    size_t len = 0;
    if (s->state==2) {
        curl_ws_send(s->easy,"\x03\xe8",2,&len,0,CURLWS_CLOSE);
        return socket_end(r,self,1000);
    }
    char buf[16384];
    const struct curl_ws_frame *meta;
    CURLcode rc = curl_ws_recv(s->easy,buf,sizeof buf,&len,&meta);
    if (rc==CURLE_AGAIN)
        return;
    if (rc || !meta)
        return socket_end(r,self,1006);
    if (meta->flags&CURLWS_CLOSE) {
        unsigned code = len>=2 ? ((uint8_t)buf[0]<<8)|(uint8_t)buf[1] : 1005;
        size_t sent;
        curl_ws_send(s->easy,buf,len,&sent,0,CURLWS_CLOSE);
        return socket_end(r,self,code);
    }
    if (!(meta->flags&(CURLWS_TEXT|CURLWS_BINARY)))
        return;
    if (receive(buf,1,len,&s->input)!=len)
        return socket_end(r,self,1006);
    if (meta->bytesleft || (meta->flags&CURLWS_CONT))
        return;
    rlw_val ev = rlw_instance(r,"MessageEvent");
    if (meta->flags&CURLWS_TEXT) {
        rlw_set(r,ev,"data",rlw_string(r,s->input.bytes ? s->input.bytes : "",s->input.size));
    } else {
        rlw_val array = rlw_u8_copy(r,(uint8_t *)s->input.bytes,s->input.size);
        rlw_set(r,ev,"data",rlw_get(r,array,"buffer"));
        rlw_release(r,array);
    }
    s->input.size = 0;
    socket_event(r,self,"onmessage",ev);
}

static rlw_val websocket(rlw_realm *r, void *data, rlw_val self, const rlw_val *a, unsigned n)
{
    (void)self;
    fetch_config *cfg = data;
    const char *url = n ? clean(r,a[0]) : NULL;
    socket_state *s = calloc(1,sizeof *s);
    if (!s)
        rl_stop("wasm", "WebAssembly cannot allocate WebSocket state");
    s->failed = !url || !cfg->bundle || init_status || !(s->multi=curl_multi_init()) ||
        !(s->easy=curl_easy_init()) || curl_easy_setopt(s->easy,CURLOPT_URL,url) ||
        curl_easy_setopt(s->easy,CURLOPT_PROTOCOLS_STR,"wss") ||
        curl_easy_setopt(s->easy,CURLOPT_DISALLOW_USERNAME_IN_URL,1L) ||
        curl_easy_setopt(s->easy,CURLOPT_USERAGENT,cfg->agent) ||
        curl_easy_setopt(s->easy,CURLOPT_CAINFO,cfg->bundle) ||
        curl_easy_setopt(s->easy,CURLOPT_CAPATH,NULL) ||
        curl_easy_setopt(s->easy,CURLOPT_CONNECTTIMEOUT,10L) ||
        curl_easy_setopt(s->easy,CURLOPT_NOSIGNAL,1L) ||
        curl_easy_setopt(s->easy,CURLOPT_CONNECT_ONLY,2L) ||
        curl_multi_add_handle(s->multi,s->easy)!=CURLM_OK;
    rlw_val obj = rlw_instance(r,"WebSocket");
    rlw_set(r,obj,"\001socket",rlw_host(r,WS_HOST,s,socket_drop));
    rlw_set(r,obj,"readyState",rlw_number(r,0));
    rlw_set(r,obj,"send",rlw_function(r,socket_send,NULL));
    rlw_set(r,obj,"close",rlw_function(r,socket_close,NULL));
    rlw_watch(r,obj,socket_poll);
    return obj;
}

static void drop_config(rlw_realm *r, void *data)
{
    (void)r;
    fetch_config *config = data;
    free(config->agent);
    free(config->bundle);
    free(config);
}

void rlw_fetch_attach(rlw_loop *loop, rlw_val global, const char *ca_bundle)
{
    pthread_once(&init,initialize);
    rlw_realm *r = rlw_loop_realm(loop);
    fetch_config *config = malloc(sizeof *config);
    if (!config)
        rl_stop("wasm", "WebAssembly cannot allocate fetch configuration");
    rlw_val nav = rlw_get(r,global,"navigator"), ua = rlw_get(r,nav,"userAgent");
    const char *agent = clean(r,ua);
    *config = (fetch_config){loop,host_bundle(ca_bundle),agent ? strdup(agent) : NULL};
    rlw_release(r,ua);
    rlw_release(r,nav);
    fetch_config *socket_config = malloc(sizeof *socket_config);
    if (!socket_config)
        rl_stop("wasm", "WebAssembly cannot allocate WebSocket configuration");
    *socket_config = (fetch_config){loop,host_bundle(ca_bundle),config->agent ? strdup(config->agent) : NULL};
    rlw_set(r,global,"WebSocket",rlw_function_owning(r,websocket,socket_config,drop_config));
    rlw_set(r,global,"fetch",rlw_function_owning(r,fetch,config,drop_config));
    rlw_set(r,global,"AbortController",rlw_function(r,controller,NULL));
    rlw_set(r,global,"Headers",rlw_function(r,make_headers,NULL));
    rlw_set(r,global,"Request",rlw_function(r,make_request,NULL));
}
