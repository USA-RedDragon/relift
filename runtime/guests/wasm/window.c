#include "window.h"
#include <relift/finish.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    rlw_val target, type, fn;
} listener;

struct rlw_window {
    rlw_realm *r;
    SDL_Window *window;
    rlw_val global, doc, canvas, store;
    listener *listeners;
    size_t count;
    Uint64 start;
    rlw_val *observers;
    size_t nobservers;
};

static rlw_val text(rlw_realm *r, const char *s) { return rlw_string(r, s, strlen(s)); }

static rlw_val observe(rlw_realm *r, void *data, rlw_val self, const rlw_val *a, unsigned n)
{
    rlw_window *w = data;
    if (!n || a[0] != w->canvas)
        return RLW_UNDEFINED;
    for (size_t i=0;i<w->nobservers;i++)
        if (w->observers[i] == self)
            return RLW_UNDEFINED;
    rlw_val *p = realloc(w->observers,(w->nobservers+1)*sizeof *p);
    if (!p)
        rl_stop("wasm", "WebAssembly cannot grow the window observer list");
    w->observers = p;
    p[w->nobservers++] = rlw_retain(r,self);
    rlw_set(r,self,"\001pending",RLW_TRUE);
    return RLW_UNDEFINED;
}

static rlw_val disconnect(rlw_realm *r, void *data, rlw_val self, const rlw_val *a, unsigned n)
{
    rlw_window *w = data;
    if (n && a[0] != w->canvas)
        return RLW_UNDEFINED;
    for (size_t i=0;i<w->nobservers;i++)
        if (w->observers[i] == self) {
            w->observers[i] = w->observers[--w->nobservers];
            rlw_set(r,self,"\001pending",RLW_FALSE);
            rlw_release(r,self);
            break;
        }
    return RLW_UNDEFINED;
}

static rlw_val observer(rlw_realm *r, void *data, const rlw_val *args, unsigned n, const char *kind)
{
    if (!n || rlw_kind(r,args[0])!=RLW_K_FUNCTION)
        return RLW_UNDEFINED;
    rlw_val obj = rlw_instance(r,kind);
    rlw_set(r,obj,"\001callback",rlw_retain(r,args[0]));
    rlw_set(r,obj,"observe",rlw_function(r,observe,data));
    rlw_set(r,obj,"disconnect",rlw_function(r,disconnect,data));
    rlw_set(r,obj,"unobserve",rlw_function(r,disconnect,data));
    return obj;
}

static rlw_val resize_observer(rlw_realm *r, void *data, rlw_val self, const rlw_val *args, unsigned n)
{
    (void)self;
    return observer(r,data,args,n,"ResizeObserver");
}

static rlw_val intersection_observer(rlw_realm *r, void *data, rlw_val self, const rlw_val *args, unsigned n)
{
    (void)self;
    return observer(r,data,args,n,"IntersectionObserver");
}

void rlw_window_flush(rlw_window *w)
{
    rlw_realm *r = w->r;
    size_t count = w->nobservers;
    rlw_val *snapshot = calloc(count,sizeof *snapshot);
    if (!snapshot && count)
        rl_stop("wasm", "WebAssembly cannot snapshot window observers");
    for (size_t i=0;i<count;i++)
        snapshot[i] = rlw_retain(r,w->observers[i]);
    for (size_t i=0;i<count;i++) {
        rlw_val obj = snapshot[i];
        if (rlw_get(r,obj,"\001pending")==RLW_TRUE) {
            rlw_set(r,obj,"\001pending",RLW_FALSE);
            int resize = rlw_instanceof(r,obj,"ResizeObserver");
            rlw_val entry = rlw_instance(r,resize ? "ResizeObserverEntry" : "IntersectionObserverEntry");
            rlw_set(r,entry,"target",rlw_retain(r,w->canvas));
            rlw_val rect = rlw_instance(r,"DOMRectReadOnly");
            rlw_set(r,rect,"width",rlw_get(r,w->canvas,"clientWidth"));
            rlw_set(r,rect,"height",rlw_get(r,w->canvas,"clientHeight"));
            rlw_set(r,entry,resize ? "contentRect" : "boundingClientRect",rect);
            if (!resize) {
                int visible = !(SDL_GetWindowFlags(w->window) & (SDL_WINDOW_HIDDEN|SDL_WINDOW_MINIMIZED));
                rlw_set(r,entry,"isIntersecting",rlw_bool(visible));
                rlw_set(r,entry,"intersectionRatio",rlw_number(r,visible));
            }
            rlw_val args[] = {rlw_array(r),obj};
            rlw_push(r,args[0],entry);
            rlw_val cb = rlw_get(r,obj,"\001callback");
            rlw_release(r,rlw_call(r,cb,obj,args,2));
            rlw_release(r,cb);
            rlw_release(r,args[0]);
        }
        rlw_release(r,obj);
    }
    free(snapshot);
    rlw_run_microtasks(r);
}

static rlw_val permission_query(rlw_realm *r, void *data, rlw_val self, const rlw_val *args, unsigned n)
{
    (void)data; (void)self; (void)args; (void)n;
    rlw_val status = rlw_instance(r,"PermissionStatus");
    rlw_set(r,status,"state",text(r,"denied"));
    rlw_val promise = rlw_resolved(r,status);
    rlw_release(r,status);
    return promise;
}

static rlw_val illegal_constructor(rlw_realm *r, void *data, rlw_val self, const rlw_val *a, unsigned n)
{
    (void)data; (void)self; (void)a; (void)n;
    return rlw_instance(r,"TypeError");
}

static rlw_val performance_now(rlw_realm *r, void *data, rlw_val self, const rlw_val *a, unsigned n)
{
    (void)self; (void)a; (void)n;
    rlw_window *w = data;
    return rlw_number(r,(SDL_GetTicksNS()-w->start)/1e6);
}

static rlw_val find_element(rlw_realm *r, void *data, rlw_val self, const rlw_val *a, unsigned n)
{
    (void)self;
    rlw_window *w = data;
    rlw_val id = rlw_get(r, w->canvas, "id");
    const char *key = n ? rlw_str(r, a[0], NULL) : NULL;
    const char *name = rlw_str(r, id, NULL);
    int match = key && name && !strcmp(key, name);
    rlw_release(r, id);
    return match ? rlw_retain(r, w->canvas) : RLW_NULL;
}

static rlw_val storage(rlw_realm *r, void *data, rlw_val self, const rlw_val *a, unsigned n)
{
    (void)self;
    rlw_window *w = data;
    const char *key = n ? rlw_str(r, a[0], NULL) : NULL;
    if (!key)
        return RLW_NULL;
    if (n == 2) {
        rlw_set(r, w->store, key, rlw_retain(r, a[1]));
        return RLW_UNDEFINED;
    }
    rlw_val v = rlw_get(r, w->store, key);
    return v == RLW_UNDEFINED ? RLW_NULL : v;
}

static rlw_val listen(rlw_realm *r, void *data, rlw_val self, const rlw_val *a, unsigned n, int add)
{
    rlw_window *w = data;
    const char *type = n >= 2 ? rlw_str(r, a[0], NULL) : NULL;
    if (!type || rlw_kind(r, a[1]) != RLW_K_FUNCTION)
        return RLW_UNDEFINED;
    for (size_t i = 0; i < w->count; i++) {
        listener l = w->listeners[i];
        if (self == l.target && a[1] == l.fn && !strcmp(type, rlw_str(r, l.type, NULL))) {
            if (!add) {
                rlw_release(r, l.target);
                rlw_release(r, l.fn);
                rlw_release(r, l.type);
                memmove(w->listeners+i, w->listeners+i+1, (--w->count-i)*sizeof(l));
            }
            return RLW_UNDEFINED;
        }
    }
    if (add) {
        listener *list = realloc(w->listeners, (w->count+1)*sizeof *list);
        if (!list)
            rl_stop("wasm", "WebAssembly cannot grow the event listener list");
        w->listeners = list;
        list[w->count++] = (listener){rlw_retain(r,self), rlw_retain(r,a[0]), rlw_retain(r,a[1])};
    }
    return RLW_UNDEFINED;
}

static rlw_val add_listener(rlw_realm *r, void *data, rlw_val self, const rlw_val *a, unsigned n)
{
    return listen(r, data, self, a, n, 1);
}

static rlw_val remove_listener(rlw_realm *r, void *data, rlw_val self, const rlw_val *a, unsigned n)
{
    return listen(r, data, self, a, n, 0);
}

static int media_matches(const char *query, int x, int y)
{
    return !strcmp(query,"all") || !strcmp(query,"screen") ||
        (!strcmp(query,"(orientation: landscape)") && x > y) ||
        (!strcmp(query,"(orientation: portrait)") && x <= y) ||
        (!strcmp(query,"(prefers-color-scheme: dark)") && SDL_GetSystemTheme() == SDL_SYSTEM_THEME_DARK) ||
        ((!strcmp(query,"(pointer: fine)") || !strcmp(query,"(any-pointer: fine)")) && SDL_HasMouse()) ||
        (!strcmp(query,"(pointer: coarse)") && !SDL_HasMouse() && SDL_HasScreenKeyboardSupport());
}

static rlw_val media_listener(rlw_realm *r, void *data, rlw_val self, const rlw_val *a, unsigned n)
{
    if (!n)
        return RLW_UNDEFINED;
    rlw_val args[] = {text(r,"change"),a[0]};
    rlw_val result = listen(r,data,self,args,2,1);
    rlw_release(r,args[0]);
    return result;
}

static rlw_val media_remove(rlw_realm *r, void *data, rlw_val self, const rlw_val *a, unsigned n)
{
    if (!n)
        return RLW_UNDEFINED;
    rlw_val args[] = {text(r,"change"),a[0]};
    rlw_val result = listen(r,data,self,args,2,0);
    rlw_release(r,args[0]);
    return result;
}

static rlw_val match_media(rlw_realm *r, void *data, rlw_val self, const rlw_val *args, unsigned n)
{
    (void)self;
    rlw_window *w = data;
    const char *query = n ? rlw_str(r,args[0],NULL) : NULL;
    if (!query)
        return RLW_NULL;
    int x, y;
    if (!SDL_GetWindowSize(w->window,&x,&y))
        return RLW_NULL;
    int matches = media_matches(query,x,y);
    rlw_val list = rlw_instance(r,"MediaQueryList");
    rlw_set(r,list,"matches",rlw_bool(matches));
    rlw_set(r,list,"media",rlw_retain(r,args[0]));
    rlw_set(r,list,"addEventListener",rlw_function(r,add_listener,w));
    rlw_set(r,list,"removeEventListener",rlw_function(r,remove_listener,w));
    rlw_set(r,list,"addListener",rlw_function(r,media_listener,w));
    rlw_set(r,list,"removeListener",rlw_function(r,media_remove,w));
    return list;
}

static rlw_val attribute(rlw_realm *r, void *data, rlw_val self, const rlw_val *args, unsigned n)
{
    const char *name = n ? rlw_str(r,args[0],NULL) : NULL;
    if (!name)
        return RLW_NULL;
    rlw_val fields = rlw_get(r,self,"\001properties");
    rlw_val result = RLW_UNDEFINED;
    if (n >= 2)
        rlw_set(r,fields,name,rlw_retain(r,args[1]));
    else {
        result = rlw_get(r,fields,name);
        if (result == RLW_UNDEFINED)
            result = data ? text(r,"") : RLW_NULL;
    }
    rlw_release(r,fields);
    return result;
}

static rlw_val computed(rlw_realm *r, void *data, rlw_val self, const rlw_val *a, unsigned n)
{
    (void)data; (void)self;
    return n ? rlw_get(r,a[0],"style") : RLW_NULL;
}

static rlw_val focus(rlw_realm *r, void *data, rlw_val self, const rlw_val *a, unsigned n)
{
    (void)a; (void)n;
    rlw_window *w = data;
    rlw_set(r,w->doc,"activeElement",rlw_retain(r,self));
    return RLW_UNDEFINED;
}

static rlw_val get_context(rlw_realm *r, void *data, rlw_val self, const rlw_val *args, unsigned n)
{
    const char *kind = n ? rlw_str(r, args[0], NULL) : NULL;
    if (!kind || strcmp(kind, "webgpu"))
        return RLW_NULL;
    rlw_val context = rlw_get(r, self, "\001context");
    if (context != RLW_UNDEFINED)
        return context;
    rlw_window *w = data;
    rlw_val nav = rlw_get(r, w->global, "navigator");
    rlw_val gpu = rlw_get(r, nav, "gpu");
    rlw_val create = rlw_get(r, gpu, "\001canvas");
    context = rlw_call(r, create, gpu, &self, 1);
    rlw_release(r, create);
    rlw_release(r, gpu);
    rlw_release(r, nav);
    if (context == RLW_UNDEFINED)
        return RLW_NULL;
    rlw_set(r, self, "\001context", rlw_retain(r, context));
    return context;
}

static rlw_val offscreen_canvas(rlw_realm *r, void *data, rlw_val self, const rlw_val *args, unsigned n)
{
    (void)self;
    if (n != 2 || rlw_kind(r, args[0]) != RLW_K_NUMBER || rlw_kind(r, args[1]) != RLW_K_NUMBER)
        return RLW_UNDEFINED;
    rlw_val canvas = rlw_instance(r, "OffscreenCanvas");
    rlw_set(r, canvas, "width", rlw_retain(r, args[0]));
    rlw_set(r, canvas, "height", rlw_retain(r, args[1]));
    rlw_set(r, canvas, "getContext", rlw_function(r, get_context, data));
    return canvas;
}

static void element(rlw_window *w, rlw_val obj)
{
    rlw_realm *r = w->r;
    if (rlw_instanceof(r, obj, "HTMLCanvasElement"))
        rlw_set(r, obj, "getContext", rlw_function(r, get_context, w));
    rlw_val style = rlw_instance(r,"CSSStyleDeclaration"), fields = rlw_object(r);
    rlw_set(r,fields,"box-sizing",text(r,"content-box"));
    rlw_set(r,fields,"display",text(r,"block"));
    rlw_set(r,style,"\001properties",fields);
    rlw_set(r,style,"setProperty",rlw_function(r,attribute,w));
    rlw_set(r,style,"getPropertyValue",rlw_function(r,attribute,w));
    rlw_set(r,obj,"style",style);
    rlw_set(r,obj,"\001properties",rlw_object(r));
    rlw_set(r,obj,"setAttribute",rlw_function(r,attribute,NULL));
    rlw_set(r,obj,"getAttribute",rlw_function(r,attribute,NULL));
    rlw_set(r,obj,"focus",rlw_function(r,focus,w));
}

static rlw_val create_element(rlw_realm *r, void *data, rlw_val self, const rlw_val *a, unsigned n)
{
    (void)self;
    const char *tag = n ? rlw_str(r,a[0],NULL) : NULL;
    if (!tag || !*tag)
        return RLW_UNDEFINED;
    int canvas = !SDL_strcasecmp(tag,"canvas");
    rlw_val obj = rlw_instance(r,canvas ? "HTMLCanvasElement" :
        !SDL_strcasecmp(tag,"a") ? "HTMLAnchorElement" : "HTMLElement");
    element(data,obj);
    rlw_set(r,obj,"addEventListener",rlw_function(r,add_listener,data));
    rlw_set(r,obj,"removeEventListener",rlw_function(r,remove_listener,data));
    if (canvas) {
        rlw_set(r,obj,"width",rlw_number(r,300));
        rlw_set(r,obj,"height",rlw_number(r,150));
    }
    return obj;
}

static void size(rlw_window *w, int x, int y)
{
    rlw_realm *r = w->r;
    rlw_val style = rlw_get(r,w->canvas,"style"), fields = rlw_get(r,style,"\001properties");
    char buf[32];
    SDL_snprintf(buf,sizeof buf,"%dpx",x);
    rlw_set(r,fields,"width",text(r,buf));
    SDL_snprintf(buf,sizeof buf,"%dpx",y);
    rlw_set(r,fields,"height",text(r,buf));
    rlw_release(r,fields); rlw_release(r,style);
    rlw_set(r, w->canvas, "width", rlw_number(r,x));
    rlw_set(r, w->canvas, "height", rlw_number(r,y));
    rlw_set(r, w->canvas, "clientWidth", rlw_number(r,x));
    rlw_set(r, w->canvas, "clientHeight", rlw_number(r,y));
    rlw_set(r, w->global, "innerWidth", rlw_number(r,x));
    rlw_set(r, w->global, "innerHeight", rlw_number(r,y));
}

static rlw_val cancel_event(rlw_realm *r, void *key, rlw_val self, const rlw_val *args, unsigned n)
{
    (void)args; (void)n;
    rlw_set(r,self,key,RLW_TRUE);
    return RLW_UNDEFINED;
}

static rlw_val capture_pointer(rlw_realm *r, void *op, rlw_val self, const rlw_val *args, unsigned n)
{
    if (!n || rlw_num(r,args[0])!=1)
        return !op ? RLW_FALSE : RLW_UNDEFINED;
    if (!op)
        return rlw_bool(rlw_get(r,self,"\001captured")==RLW_TRUE);
    rlw_set(r,self,"\001captured",rlw_bool(!strcmp(op,"set")));
    return RLW_UNDEFINED;
}

rlw_window *rlw_window_new(rlw_realm *r, SDL_Window *window, const char *id, const char *href)
{
    int x, y;
    if (!SDL_GetWindowSize(window, &x, &y))
        return NULL;
    rlw_window *w = calloc(1, sizeof *w);
    if (!w)
        rl_stop("wasm", "WebAssembly cannot allocate a window");
    w->r = r;
    w->window = window;
    w->global = rlw_instance(r,"Window");
    rlw_set(r,w->global,"OffscreenCanvas",rlw_function(r,offscreen_canvas,w));
    rlw_set(r,w->global,"Window",rlw_function(r,illegal_constructor,NULL));
    rlw_val nav = rlw_instance(r,"Navigator"), permissions = rlw_instance(r,"Permissions");
    rlw_set(r,permissions,"query",rlw_function(r,permission_query,NULL));
    rlw_set(r,nav,"permissions",permissions);
    rlw_set(r,nav,"userAgent",text(r,"relift"));
    rlw_set(r,nav,"hardwareConcurrency",rlw_number(r,SDL_GetNumLogicalCPUCores()));
    rlw_set(r,w->global,"navigator",nav);
    rlw_set(r,w->global,"matchMedia",rlw_function(r,match_media,w));
    rlw_set(r,w->global,"ResizeObserver",rlw_function(r,resize_observer,w));
    rlw_set(r,w->global,"IntersectionObserver",rlw_function(r,intersection_observer,w));
    w->start = SDL_GetTicksNS();
    SDL_Time origin;
    rlw_val performance = rlw_instance(r,"Performance");
    if (SDL_GetCurrentTime(&origin))
        rlw_set(r,performance,"timeOrigin",rlw_number(r,origin/1e6));
    rlw_set(r,performance,"now",rlw_function(r,performance_now,w));
    rlw_set(r,w->global,"performance",performance);
    w->doc = rlw_instance(r,"Document");
    w->canvas = rlw_instance(r,"HTMLCanvasElement");
    rlw_set(r,w->canvas,"setPointerCapture",rlw_function(r,capture_pointer,"set"));
    rlw_set(r,w->canvas,"releasePointerCapture",rlw_function(r,capture_pointer,"release"));
    rlw_set(r,w->canvas,"hasPointerCapture",rlw_function(r,capture_pointer,NULL));
    w->store = rlw_object(r);
    rlw_val targets[] = {w->global, w->doc, w->canvas};
    for (unsigned i = 0; i < 3; i++) {
        rlw_set(r, targets[i], "addEventListener", rlw_function(r, add_listener, w));
        rlw_set(r, targets[i], "removeEventListener", rlw_function(r, remove_listener, w));
    }
    rlw_val loc = rlw_instance(r,"Location"), store = rlw_instance(r,"Storage");
    rlw_set(r, loc, "href", text(r, href));
    rlw_set(r, w->global, "location", loc);
    rlw_set(r, store, "getItem", rlw_function(r, storage, w));
    rlw_set(r, store, "setItem", rlw_function(r, storage, w));
    rlw_set(r, w->global, "localStorage", store);
    rlw_set(r, w->global, "document", rlw_retain(r, w->doc));
    rlw_set(r, w->global, "devicePixelRatio", rlw_number(r,SDL_GetWindowDisplayScale(window)));
    rlw_set(r,w->doc,"createElement",rlw_function(r,create_element,w));
    rlw_set(r, w->doc, "getElementById", rlw_function(r, find_element, w));
    rlw_set(r, w->doc, "visibilityState", text(r,"visible"));
    rlw_set(r, w->canvas, "id", text(r,id));
    element(w,w->canvas);
    rlw_set(r,w->global,"getComputedStyle",rlw_function(r,computed,NULL));
    size(w, x, y);
    return w;
}

rlw_val rlw_window_global(rlw_window *w) { return rlw_retain(w->r, w->global); }
rlw_val rlw_window_canvas(rlw_window *w) { return rlw_retain(w->r, w->canvas); }

void rlw_window_free(rlw_window *w)
{
    for (size_t i = 0; i < w->count; i++) {
        rlw_release(w->r, w->listeners[i].target);
        rlw_release(w->r, w->listeners[i].fn);
        rlw_release(w->r, w->listeners[i].type);
    }
    free(w->listeners);
    for (size_t i=0;i<w->nobservers;i++)
        rlw_release(w->r,w->observers[i]);
    free(w->observers);
    rlw_release(w->r,w->global);
    rlw_release(w->r,w->doc);
    rlw_release(w->r,w->canvas);
    rlw_release(w->r,w->store);
    free(w);
}

static void media_update(rlw_window *w, int x, int y)
{
    rlw_realm *r = w->r;
    listener *copy = calloc(w->count,sizeof *copy);
    if (!copy && w->count)
        rl_stop("wasm", "WebAssembly cannot copy event listeners");
    size_t n = 0;
    for (size_t i=0;i<w->count;i++) {
        listener l = w->listeners[i];
        if (!rlw_instanceof(r,l.target,"MediaQueryList") || strcmp(rlw_str(r,l.type,NULL),"change"))
            continue;
        rlw_val media = rlw_get(r,l.target,"media"), old = rlw_get(r,l.target,"matches");
        const char *query = rlw_str(r,media,NULL);
        rlw_val matches = rlw_bool(query && media_matches(query,x,y));
        if (matches != old)
            copy[n++] = (listener){rlw_retain(r,l.target),matches,rlw_retain(r,l.fn)};
        rlw_release(r,media); rlw_release(r,old);
    }
    for (size_t i=0;i<n;i++) {
        listener l = copy[i];
        rlw_set(r,l.target,"matches",l.type);
        rlw_val event = rlw_instance(r,"MediaQueryListEvent");
        rlw_set(r,event,"matches",l.type);
        rlw_set(r,event,"media",rlw_get(r,l.target,"media"));
        rlw_release(r,rlw_call(r,l.fn,l.target,&event,1));
        rlw_release(r,event); rlw_release(r,l.target); rlw_release(r,l.fn);
    }
    free(copy);
}

void rlw_window_event(rlw_window *w, const SDL_Event *event)
{
    SDL_Window *origin = SDL_GetWindowFromEvent(event);
    if (origin && origin != w->window)
        return;
    rlw_realm *r = w->r;
    const char *type;
    rlw_val e;
    switch (event->type) {
    case SDL_EVENT_MOUSE_MOTION: {
        type = "pointermove";
        SDL_MouseButtonFlags state = event->motion.state;
        unsigned buttons = (state & (SDL_BUTTON_LMASK|SDL_BUTTON_X1MASK|SDL_BUTTON_X2MASK)) |
                           ((state & SDL_BUTTON_MMASK) << 1) | ((state & SDL_BUTTON_RMASK) >> 1);
        e = rlw_instance(r,"PointerEvent");
        rlw_set(r,e,"clientX",rlw_number(r,event->motion.x));
        rlw_set(r,e,"clientY",rlw_number(r,event->motion.y));
        rlw_set(r,e,"button",rlw_number(r,-1));
        rlw_set(r,e,"buttons",rlw_number(r,buttons));
        rlw_set(r,e,"pointerType",text(r,"mouse"));
        break;
    }
    case SDL_EVENT_MOUSE_BUTTON_DOWN:
    case SDL_EVENT_MOUSE_BUTTON_UP:
        type = event->type == SDL_EVENT_MOUSE_BUTTON_DOWN ? "pointerdown" : "pointerup";
        e = rlw_instance(r,"PointerEvent");
        rlw_set(r,e,"clientX",rlw_number(r,event->button.x));
        rlw_set(r,e,"clientY",rlw_number(r,event->button.y));
        rlw_set(r,e,"button",rlw_number(r,event->button.button-1));
        rlw_set(r,e,"pointerType",text(r,"mouse"));
        break;
    case SDL_EVENT_KEY_DOWN:
    case SDL_EVENT_KEY_UP:
        type = event->type == SDL_EVENT_KEY_DOWN ? "keydown" : "keyup";
        e = rlw_instance(r,"KeyboardEvent");
        rlw_set(r,e,"key",text(r,SDL_GetKeyName(event->key.key)));
        rlw_set(r,e,"repeat",rlw_bool(event->key.repeat));
        break;
    case SDL_EVENT_WINDOW_RESIZED:
        for (size_t i=0;i<w->nobservers;i++)
            rlw_set(r,w->observers[i],"\001pending",RLW_TRUE);
        type = "resize";
        size(w,event->window.data1,event->window.data2);
        media_update(w,event->window.data1,event->window.data2);
        e = rlw_instance(r,"Event");
        break;
    default: return;
    }
    rlw_set(r,e,"type",text(r,type));
    if (rlw_instanceof(r,e,"PointerEvent")) {
        rlw_set(r,e,"pointerId",rlw_number(r,1));
        rlw_set(r,e,"offsetX",rlw_get(r,e,"clientX"));
        rlw_set(r,e,"offsetY",rlw_get(r,e,"clientY"));
        rlw_set(r,e,"isPrimary",RLW_TRUE);
    }
    rlw_set(r,e,"defaultPrevented",RLW_FALSE);
    rlw_set(r,e,"cancelBubble",RLW_FALSE);
    rlw_set(r,e,"preventDefault",rlw_function(r,cancel_event,"defaultPrevented"));
    rlw_set(r,e,"stopPropagation",rlw_function(r,cancel_event,"cancelBubble"));
    rlw_set(r,e,"target",rlw_retain(r,w->canvas));
    listener *snapshot = malloc(w->count*sizeof *snapshot);
    if (!snapshot && w->count)
        rl_stop("wasm", "WebAssembly cannot snapshot event listeners");
    size_t n = 0;
    for (size_t i = 0; i < w->count; i++) {
        listener l = w->listeners[i];
        if (!strcmp(type,rlw_str(r,l.type,NULL))) {
            rlw_retain(r,l.fn);
            snapshot[n++] = l;
        }
    }
    rlw_val path[] = {w->canvas,w->doc,w->global};
    for (size_t j=0;j<3 && rlw_get(r,e,"cancelBubble")!=RLW_TRUE;j++) {
        for (size_t i=0;i<n;i++)
            if (snapshot[i].target==path[j])
                rlw_release(r,rlw_call(r,snapshot[i].fn,path[j],&e,1));
    }
    for (size_t i=0;i<n;i++)
        rlw_release(r,snapshot[i].fn);
    if (event->type==SDL_EVENT_MOUSE_BUTTON_UP)
        rlw_set(r,w->canvas,"\001captured",RLW_FALSE);
    free(snapshot);
    rlw_release(r,e);
    rlw_run_microtasks(r);
}
