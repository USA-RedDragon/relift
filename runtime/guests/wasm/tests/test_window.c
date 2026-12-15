#include "window.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

static int observed;
static rlw_val observe(rlw_realm *r, void *data, rlw_val self, const rlw_val *args, unsigned n)
{
    (void)data; (void)self;
    assert(n==2 && rlw_length(r,args[0])==1);
    rlw_val entry = rlw_index(r,args[0],0);
    rlw_val rect = rlw_get(r,entry,"contentRect"), width = rlw_get(r,rect,"width");
    assert(rlw_num(r,width)==(observed ? 310 : 320));
    rlw_release(r,width); rlw_release(r,rect); rlw_release(r,entry);
    observed++;
    return RLW_UNDEFINED;
}

static int changes;
static rlw_val changed(rlw_realm *r, void *data, rlw_val self, const rlw_val *args, unsigned n)
{
    (void)data;
    assert(n==1 && rlw_instanceof(r,self,"MediaQueryList"));
    assert(rlw_get(r,args[0],"matches")==RLW_FALSE);
    changes++;
    return RLW_UNDEFINED;
}

static rlw_val call(rlw_realm *, rlw_val, const char *, rlw_val *, unsigned);
static int calls;
static rlw_val pointer(rlw_realm *r, void *data, rlw_val self, const rlw_val *args, unsigned n)
{
    (void)data;
    assert(rlw_instanceof(r, self, "HTMLCanvasElement") && n == 1);
    assert(rlw_get(r,args[0],"defaultPrevented")==RLW_FALSE);
    call(r,args[0],"preventDefault",NULL,0);
    assert(rlw_get(r,args[0],"defaultPrevented")==RLW_TRUE);
    call(r,args[0],"stopPropagation",NULL,0);
    assert(rlw_get(r,args[0],"cancelBubble")==RLW_TRUE);
    rlw_val id=rlw_get(r,args[0],"pointerId");
    assert(rlw_num(r,id)==1);
    call(r,self,"setPointerCapture",&id,1);
    assert(call(r,self,"hasPointerCapture",&id,1)==RLW_TRUE);
    rlw_release(r,id);
    rlw_val x = rlw_get(r, args[0], "clientX");
    assert(rlw_num(r, x) == 18);
    rlw_val ox=rlw_get(r,args[0],"offsetX"), oy=rlw_get(r,args[0],"offsetY");
    assert(rlw_num(r,ox)==18 && rlw_num(r,oy)==(calls ? 12 : 9));
    rlw_release(r,ox); rlw_release(r,oy);
    rlw_release(r, x);
    if (calls) {
        rlw_val buttons=rlw_get(r,args[0],"buttons"), button=rlw_get(r,args[0],"button");
        assert(rlw_num(r,buttons)==1 && rlw_num(r,button)==-1);
        rlw_release(r,buttons); rlw_release(r,button);
    }
    calls++;
    return RLW_UNDEFINED;
}

static rlw_val call(rlw_realm *r, rlw_val self, const char *name, rlw_val *args, unsigned n)
{
    rlw_val f = rlw_get(r, self, name);
    assert(rlw_kind(r, f) == RLW_K_FUNCTION);
    rlw_val v = rlw_call(r, f, self, args, n);
    rlw_release(r, f);
    return v;
}

int main(void)
{
    SDL_SetHint(SDL_HINT_VIDEO_DRIVER, "dummy");
    assert(SDL_Init(SDL_INIT_VIDEO));
    SDL_Window *s = SDL_CreateWindow("test", 320, 200, SDL_WINDOW_HIDDEN);
    assert(s);
    rlw_realm *r = rlw_realm_new();
    rlw_window *w = rlw_window_new(r, s, "test-canvas", "https://localhost/");
    rlw_val win = rlw_window_global(w);
    assert(rlw_instanceof(r, win, "Window"));
    rlw_val constructor = rlw_get(r,win,"Window");
    assert(rlw_kind(r,constructor) == RLW_K_FUNCTION);
    rlw_release(r,constructor);
    rlw_val performance = rlw_get(r,win,"performance");
    rlw_val origin = rlw_get(r,performance,"timeOrigin");
    rlw_val now = call(r,performance,"now",NULL,0);
    assert(rlw_num(r,origin) > 0 && rlw_num(r,now) >= 0);
    rlw_release(r,origin); rlw_release(r,now); rlw_release(r,performance);
    rlw_val nav = rlw_get(r,win,"navigator"), permissions = rlw_get(r,nav,"permissions");
    rlw_val descriptor = rlw_object(r);
    rlw_set(r,descriptor,"name",rlw_string(r,"geolocation",11));
    rlw_val promise = call(r,permissions,"query",&descriptor,1);
    rlw_val status = rlw_promise_value(r,promise), state = rlw_get(r,status,"state");
    assert(rlw_instanceof(r,status,"PermissionStatus") && !strcmp(rlw_str(r,state,NULL),"denied"));
    rlw_release(r,state); rlw_release(r,status); rlw_release(r,promise);
    rlw_release(r,descriptor); rlw_release(r,permissions); rlw_release(r,nav);
    rlw_val media = rlw_string(r,"(orientation: landscape)",24);
    rlw_val list = call(r,win,"matchMedia",&media,1);
    assert(rlw_instanceof(r,list,"MediaQueryList") && rlw_get(r,list,"matches") == RLW_TRUE);
    rlw_val change = rlw_function(r,changed,NULL);
    call(r,list,"addListener",&change,1);
    SDL_Event resize = {.window={.type=SDL_EVENT_WINDOW_RESIZED,.windowID=SDL_GetWindowID(s),.data1=180,.data2=320}};
    rlw_window_event(w,&resize);
    assert(changes==1 && rlw_get(r,list,"matches")==RLW_FALSE);
    call(r,list,"removeListener",&change,1);
    resize.window.data1=320; resize.window.data2=200;
    rlw_window_event(w,&resize);
    assert(changes==1);
    rlw_release(r,change); rlw_release(r,list); rlw_release(r,media);
    rlw_val doc = rlw_get(r, win, "document"), id = rlw_string(r, "test-canvas", 11);
    rlw_val canvas = call(r, doc, "getElementById", &id, 1);
    rlw_val tag = rlw_string(r,"canvas",6);
    rlw_val detached = call(r,doc,"createElement",&tag,1);
    assert(rlw_instanceof(r,detached,"HTMLCanvasElement") && detached!=canvas);
    rlw_val api = rlw_string(r,"webgpu",6);
    assert(call(r,canvas,"getContext",&api,1)==RLW_NULL);
    assert(call(r,detached,"getContext",&api,1)==RLW_NULL);
    rlw_val dims[]={rlw_number(r,13),rlw_number(r,27)};
    rlw_val offscreen=call(r,win,"OffscreenCanvas",dims,2);
    assert(rlw_instanceof(r,offscreen,"OffscreenCanvas"));
    assert(call(r,offscreen,"getContext",&api,1)==RLW_NULL);
    rlw_val x=rlw_get(r,offscreen,"width"), y=rlw_get(r,offscreen,"height");
    assert(rlw_num(r,x)==13 && rlw_num(r,y)==27);
    rlw_release(r,x); rlw_release(r,y); rlw_release(r,offscreen);
    rlw_release(r,dims[0]); rlw_release(r,dims[1]);
    rlw_release(r,api);
    rlw_val dw = rlw_get(r,detached,"width");
    assert(rlw_num(r,dw)==300);
    rlw_release(r,dw); rlw_release(r,detached); rlw_release(r,tag);
    assert(rlw_instanceof(r, canvas, "HTMLCanvasElement"));
    rlw_val attr[] = {rlw_string(r,"tabindex",8),rlw_string(r,"0",1)};
    call(r,canvas,"setAttribute",attr,2);
    rlw_val value = call(r,canvas,"getAttribute",attr,1);
    assert(!strcmp(rlw_str(r,value,NULL),"0"));
    rlw_release(r,value); rlw_release(r,attr[0]); rlw_release(r,attr[1]);
    call(r,canvas,"focus",NULL,0);
    rlw_val active = rlw_get(r,doc,"activeElement");
    assert(active == canvas); rlw_release(r,active);
    rlw_val style = call(r,win,"getComputedStyle",&canvas,1);
    rlw_val prop = rlw_string(r,"width",5);
    rlw_val css = call(r,style,"getPropertyValue",&prop,1);
    assert(!strcmp(rlw_str(r,css,NULL),"320px"));
    rlw_release(r,css); rlw_release(r,prop); rlw_release(r,style);
    rlw_val callback = rlw_function(r,observe,NULL);
    rlw_val observer = call(r,win,"ResizeObserver",&callback,1);
    call(r,observer,"observe",&canvas,1);
    assert(!observed);
    rlw_window_flush(w);
    assert(observed==1);
    resize.window.data1=310;
    rlw_window_event(w,&resize);
    rlw_window_flush(w);
    assert(observed==2);
    call(r,observer,"disconnect",NULL,0);
    resize.window.data1=320;
    rlw_window_event(w,&resize);
    rlw_window_flush(w);
    assert(observed==2);
    rlw_release(r,callback); rlw_release(r,observer);
    rlw_val width = rlw_get(r, canvas, "width");
    assert(rlw_num(r, width) == 320);
    rlw_release(r, width);
    rlw_val a[] = {rlw_string(r, "pointerdown", 11), rlw_function(r, pointer, NULL)};
    call(r, canvas, "addEventListener", a, 2);
    SDL_Event e = {.button = {.type=SDL_EVENT_MOUSE_BUTTON_DOWN, .windowID=SDL_GetWindowID(s),
                             .button=SDL_BUTTON_LEFT, .down=true, .x=18, .y=9}};
    assert(SDL_PushEvent(&e));
    while (SDL_PollEvent(&e)) rlw_window_event(w, &e);
    assert(calls == 1);
    call(r, canvas, "removeEventListener", a, 2);
    e.button = (SDL_MouseButtonEvent){.type=SDL_EVENT_MOUSE_BUTTON_DOWN,.windowID=SDL_GetWindowID(s),.x=18};
    rlw_window_event(w, &e);
    assert(calls == 1);
    rlw_val storage = rlw_get(r, win, "localStorage");
    rlw_release(r,a[0]);
    a[0]=rlw_string(r,"pointermove",11);
    call(r,canvas,"addEventListener",a,2);
    e.motion=(SDL_MouseMotionEvent){.type=SDL_EVENT_MOUSE_MOTION,.windowID=SDL_GetWindowID(s),
                                    .state=SDL_BUTTON_LMASK,.x=18,.y=12};
    rlw_window_event(w,&e);
    assert(calls==2);
    call(r,canvas,"removeEventListener",a,2);
    rlw_release(r, a[1]);
    a[1] = rlw_string(r, "ok", 2);
    call(r, storage, "setItem", a, 2);
    rlw_val got = call(r, storage, "getItem", a, 1);
    assert(!strcmp(rlw_str(r, got, NULL), "ok"));
    rlw_release(r, got); rlw_release(r, storage);
    rlw_release(r, a[0]); rlw_release(r, a[1]); rlw_release(r, canvas);
    rlw_release(r, id); rlw_release(r, doc); rlw_release(r, win);
    rlw_window_free(w);
    assert(!rlw_live(r));
    rlw_realm_free(r);
    SDL_DestroyWindow(s);
    SDL_Quit();
    puts("window: ok");
}