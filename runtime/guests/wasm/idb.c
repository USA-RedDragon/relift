#include "idb.h"
#include <relift/finish.h>
#include <sqlite3.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CONNECTION 0x49444243u

typedef struct {
    sqlite3 *sql;
    rlw_loop *loop;
    char *path;
    int writing, closed, aborted;
    unsigned pending;
} connection;

typedef struct {
    rlw_val target;
    void (*run)(rlw_realm *, rlw_val);
} task;

static rlw_val text(rlw_realm *r, const char *s) { return rlw_string(r,s,strlen(s)); }

static void destroy(void *data)
{
    connection *c = data;
    sqlite3_close(c->sql);
    free(c->path);
    free(c);
}

static connection *conn(rlw_realm *r, rlw_val obj)
{
    rlw_val h = rlw_get(r,obj,"\001db");
    connection *c = rlw_host_ptr(r,h,CONNECTION);
    rlw_release(r,h);
    return c;
}

static connection *connect_db(rlw_realm *r, rlw_val obj, rlw_loop *loop, const char *path)
{
    connection *c = calloc(1,sizeof *c);
    if (!c)
        rl_stop("wasm", "WebAssembly cannot allocate an IndexedDB connection");
    c->path = strdup(path);
    c->loop = loop;
    if (!c->path || sqlite3_open_v2(path,&c->sql,SQLITE_OPEN_READWRITE|SQLITE_OPEN_CREATE|SQLITE_OPEN_NOFOLLOW,NULL)!=SQLITE_OK) {
        destroy(c);
        return NULL;
    }
    sqlite3_db_config(c->sql,SQLITE_DBCONFIG_DEFENSIVE,1,NULL);
    sqlite3_db_config(c->sql,SQLITE_DBCONFIG_TRUSTED_SCHEMA,0,NULL);
    rlw_set(r,obj,"\001db",rlw_host(r,CONNECTION,c,destroy));
    return c;
}

static void drop_task(rlw_realm *r, void *data)
{
    task *t = data;
    rlw_release(r,t->target);
    free(t);
}

static rlw_val dispatch(rlw_realm *r, void *data, rlw_val self, const rlw_val *a, unsigned n)
{
    (void)self; (void)a; (void)n;
    task *t = data;
    t->run(r,t->target);
    return RLW_UNDEFINED;
}

static void schedule(connection *c, rlw_val obj, void (*run)(rlw_realm *, rlw_val))
{
    rlw_realm *r = rlw_loop_realm(c->loop);
    task *t = malloc(sizeof *t);
    if (!t)
        rl_stop("wasm", "WebAssembly cannot allocate an IndexedDB task");
    *t = (task){rlw_retain(r,obj),run};
    rlw_val fn = rlw_function_owning(r,dispatch,t,drop_task);
    rlw_loop_timeout(c->loop,fn,0);
    rlw_release(r,fn);
}

static rlw_val listen(rlw_realm *r, void *data, rlw_val self, const rlw_val *a, unsigned n)
{
    const char *key = n>=2 ? rlw_str(r,a[0],NULL) : NULL;
    if (!key || rlw_kind(r,a[1])!=RLW_K_FUNCTION)
        return RLW_UNDEFINED;
    char name[64];
    snprintf(name,sizeof name,"on%s",key);
    rlw_val current = rlw_get(r,self,name);
    if (!data || current==a[1])
        rlw_set(r,self,name,data ? RLW_UNDEFINED : rlw_retain(r,a[1]));
    rlw_release(r,current);
    return RLW_UNDEFINED;
}

static rlw_val target(rlw_realm *r, const char *name)
{
    rlw_val obj = rlw_instance(r,name);
    rlw_set(r,obj,"addEventListener",rlw_function(r,listen,NULL));
    rlw_set(r,obj,"removeEventListener",rlw_function(r,listen,r));
    rlw_set(r,obj,"readyState",text(r,"pending"));
    rlw_set(r,obj,"error",RLW_NULL);
    return obj;
}

static void emit(rlw_realm *r, rlw_val obj, const char *name)
{
    rlw_val fn = rlw_get(r,obj,name), e = rlw_instance(r,"Event");
    rlw_set(r,e,"target",rlw_retain(r,obj));
    rlw_set(r,e,"type",text(r,name+2));
    rlw_release(r,rlw_call(r,fn,obj,&e,1));
    rlw_release(r,e); rlw_release(r,fn);
}

static int bind_text(sqlite3_stmt *s, int index, rlw_realm *r, rlw_val v)
{
    size_t n;
    const char *str = rlw_str(r,v,&n);
    return str && sqlite3_bind_text64(s,index,str,n,SQLITE_TRANSIENT,SQLITE_UTF8)==SQLITE_OK;
}

static sqlite3_stmt *statement(rlw_realm *r, rlw_val obj, const char *query)
{
    connection *c = conn(r,obj);
    sqlite3_stmt *s = NULL;
    if (!c || c->closed || sqlite3_prepare_v2(c->sql,query,-1,&s,NULL)!=SQLITE_OK)
        return NULL;
    rlw_val name = rlw_get(r,obj,"name");
    int ok = bind_text(s,1,r,name);
    rlw_release(r,name);
    if (!ok) {
        sqlite3_finalize(s);
        return NULL;
    }
    return s;
}

static int exists(rlw_realm *r, rlw_val obj, rlw_val name)
{
    sqlite3_stmt *s = statement(r,obj,"SELECT 1 FROM stores WHERE db=?1 AND store=?2");
    int ok = s && bind_text(s,2,r,name) && sqlite3_step(s)==SQLITE_ROW;
    sqlite3_finalize(s);
    return ok;
}

static rlw_val contains(rlw_realm *r, void *data, rlw_val self, const rlw_val *a, unsigned n)
{
    (void)data;
    return rlw_bool(n && exists(r,self,a[0]));
}

static void finish(rlw_realm *r, rlw_val tx)
{
    connection *c = conn(r,tx);
    if (!c || c->closed || c->pending)
        return;
    if (!c->aborted && sqlite3_exec(c->sql,"COMMIT",NULL,NULL,NULL)!=SQLITE_OK)
        c->aborted = 1;
    if (c->aborted)
        sqlite3_exec(c->sql,"ROLLBACK",NULL,NULL,NULL);
    c->closed = 1;
    emit(r,tx,c->aborted ? "onabort" : "oncomplete");
}

static rlw_val abort_tx(rlw_realm *r, void *data, rlw_val self, const rlw_val *a, unsigned n)
{
    (void)data; (void)a; (void)n;
    connection *c = conn(r,self);
    if (c && !c->closed)
        c->aborted = 1;
    return RLW_UNDEFINED;
}

static void answer(rlw_realm *r, rlw_val request)
{
    rlw_val tx = rlw_get(r,request,"transaction");
    connection *c = conn(r,tx);
    rlw_set(r,request,"readyState",text(r,"done"));
    if (c->aborted) {
        rlw_set(r,request,"error",rlw_instance(r,"DOMException"));
        emit(r,request,"onerror");
    } else {
        rlw_set(r,request,"result",rlw_get(r,request,"\001result"));
        emit(r,request,"onsuccess");
    }
    if (!--c->pending)
        schedule(c,tx,finish);
    rlw_release(r,tx);
}

static rlw_val operation(rlw_realm *r, void *data, rlw_val self, const rlw_val *a, unsigned n)
{
    const char *op = data;
    rlw_val tx = rlw_get(r,self,"transaction"), store = rlw_get(r,self,"name");
    connection *c = conn(r,tx);
    int put = !strcmp(op,"put"), get = !strcmp(op,"get"), clear = !strcmp(op,"clear");
    int keys = !strcmp(op,"getAllKeys"), all = keys || !strcmp(op,"getAll");
    if (!c || c->closed || c->aborted || (!get && !all && !c->writing) || n<(put ? 2u : clear || all ? 0u : 1u)) {
        rlw_release(r,tx); rlw_release(r,store);
        return RLW_UNDEFINED;
    }
    const char *query = all ? "SELECT key,value FROM records WHERE db=?1 AND store=?2 AND (?3 IS NULL OR key=?3) ORDER BY key" :
        put ? "INSERT OR REPLACE INTO records VALUES(?1,?2,?3,?4)" :
        get ? "SELECT value FROM records WHERE db=?1 AND store=?2 AND key=?3" :
        clear ? "DELETE FROM records WHERE db=?1 AND store=?2" :
        "DELETE FROM records WHERE db=?1 AND store=?2 AND key=?3";
    int range = n && !put && !clear && rlw_instanceof(r,a[0],"IDBKeyRange");
    if (range) {
        query = all ? "SELECT key,value FROM records WHERE db=?1 AND store=?2 AND key BETWEEN ?3 AND ?4 ORDER BY key" :
            get ? "SELECT value FROM records WHERE db=?1 AND store=?2 AND key BETWEEN ?3 AND ?4 ORDER BY key LIMIT 1" :
            "DELETE FROM records WHERE db=?1 AND store=?2 AND key BETWEEN ?3 AND ?4";
    }
    sqlite3_stmt *s = statement(r,tx,query);
    int ok = s && bind_text(s,2,r,store);
    if (range) {
        rlw_val lower=rlw_get(r,a[0],"lower"), upper=rlw_get(r,a[0],"upper");
        ok = ok && bind_text(s,3,r,lower) && bind_text(s,4,r,upper);
        rlw_release(r,lower); rlw_release(r,upper);
    } else if (!clear && !(all && (!n || a[0]<=RLW_NULL)))
        ok = ok && bind_text(s,3,r,a[put]);
    if (ok && put)
        ok = bind_text(s,4,r,a[0]);
    int rc = ok ? sqlite3_step(s) : SQLITE_ERROR;
    rlw_val req = target(r,"IDBRequest");
    if (all) {
        rlw_val items = rlw_array(r);
        int col = keys ? 0 : 1;
        while (rc==SQLITE_ROW) {
            const char *value = (const char *)sqlite3_column_text(s,col);
            rlw_push(r,items,rlw_string(r,value,sqlite3_column_bytes(s,col)));
            rc = sqlite3_step(s);
        }
        if (rc!=SQLITE_DONE)
            c->aborted = 1;
        rlw_set(r,req,"\001result",items);
    } else if (get && rc==SQLITE_ROW) {
        const char *value = (const char *)sqlite3_column_text(s,0);
        rlw_set(r,req,"\001result",rlw_string(r,value,sqlite3_column_bytes(s,0)));
    } else if (rc!=SQLITE_DONE) {
        c->aborted = 1;
    } else if (put) {
        rlw_set(r,req,"\001result",rlw_retain(r,a[1]));
    }
    sqlite3_finalize(s);
    rlw_release(r,store);
    rlw_set(r,req,"transaction",tx);
    c->pending++;
    schedule(c,req,answer);
    return req;
}

static rlw_val store_for(rlw_realm *r, void *data, rlw_val self, const rlw_val *a, unsigned n)
{
    (void)data;
    if (!n || !exists(r,self,a[0]))
        return RLW_UNDEFINED;
    rlw_val store = rlw_instance(r,"IDBObjectStore");
    rlw_set(r,store,"transaction",rlw_retain(r,self));
    rlw_set(r,store,"name",rlw_retain(r,a[0]));
    const char *ops[] = {"get","put","delete","clear","getAllKeys","getAll"};
    for (unsigned i=0;i<sizeof ops/sizeof *ops;i++)
        rlw_set(r,store,ops[i],rlw_function(r,operation,(void *)ops[i]));
    return store;
}

static rlw_val create_store(rlw_realm *r, void *data, rlw_val self, const rlw_val *a, unsigned n)
{
    (void)data;
    connection *c = conn(r,self);
    if (!c || !c->writing || !n)
        return RLW_UNDEFINED;
    sqlite3_stmt *s = statement(r,self,"INSERT INTO stores VALUES(?1,?2)");
    int ok = s && bind_text(s,2,r,a[0]) && sqlite3_step(s)==SQLITE_DONE;
    sqlite3_finalize(s);
    if (!ok)
        c->aborted = 1;
    return ok ? rlw_instance(r,"IDBObjectStore") : RLW_UNDEFINED;
}

static rlw_val transaction(rlw_realm *r, void *data, rlw_val self, const rlw_val *a, unsigned n)
{
    (void)data;
    connection *db = conn(r,self);
    if (!db || db->closed || !n || !exists(r,self,a[0]))
        return RLW_UNDEFINED;
    rlw_val tx = target(r,"IDBTransaction");
    connection *c = connect_db(r,tx,db->loop,db->path);
    if (!c || sqlite3_exec(c->sql,"BEGIN",NULL,NULL,NULL)!=SQLITE_OK) {
        rlw_release(r,tx);
        return RLW_UNDEFINED;
    }
    const char *mode = n>1 ? rlw_str(r,a[1],NULL) : NULL;
    c->writing = mode && !strcmp(mode,"readwrite");
    rlw_set(r,tx,"name",rlw_get(r,self,"name"));
    rlw_set(r,tx,"objectStore",rlw_function(r,store_for,NULL));
    rlw_set(r,tx,"abort",rlw_function(r,abort_tx,NULL));
    schedule(c,tx,finish);
    return tx;
}

static void open_task(rlw_realm *r, rlw_val req)
{
    rlw_val db = rlw_get(r,req,"\001dbobj"), ver = rlw_get(r,db,"version");
    connection *c = conn(r,db);
    double version = rlw_num(r,ver);
    rlw_release(r,ver);
    sqlite3_stmt *s = statement(r,db,"SELECT version FROM databases WHERE db=?1");
    int rc = s ? sqlite3_step(s) : SQLITE_ERROR;
    double old = rc==SQLITE_ROW ? sqlite3_column_double(s,0) : 0;
    sqlite3_finalize(s);
    int ok = (rc==SQLITE_ROW || rc==SQLITE_DONE) && version>=old && version>=1 && version<=9007199254740991. && floor(version)==version;
    rlw_set(r,req,"readyState",text(r,"done"));
    if (ok)
        rlw_set(r,req,"result",rlw_retain(r,db));
    if (ok && version>old) {
        ok = sqlite3_exec(c->sql,"BEGIN IMMEDIATE",NULL,NULL,NULL)==SQLITE_OK;
        if (ok) {
            c->writing = 1;
            emit(r,req,"onupgradeneeded");
            c->writing = 0;
            s = statement(r,db,"INSERT OR REPLACE INTO databases VALUES(?1,?2)");
            ok = !c->aborted && s && sqlite3_bind_double(s,2,version)==SQLITE_OK && sqlite3_step(s)==SQLITE_DONE;
            sqlite3_finalize(s);
            if (ok)
                ok = sqlite3_exec(c->sql,"COMMIT",NULL,NULL,NULL)==SQLITE_OK;
            if (!ok)
                sqlite3_exec(c->sql,"ROLLBACK",NULL,NULL,NULL);
        }
    }
    if (!ok) {
        rlw_set(r,req,"result",RLW_UNDEFINED);
        rlw_set(r,req,"error",rlw_instance(r,"DOMException"));
    }
    emit(r,req,ok ? "onsuccess" : "onerror");
    rlw_release(r,db);
}

static rlw_val open_db(rlw_realm *r, void *data, rlw_val self, const rlw_val *a, unsigned n)
{
    (void)data;
    connection *factory = conn(r,self);
    if (!factory || !n || !rlw_str(r,a[0],NULL))
        return RLW_UNDEFINED;
    rlw_val db = rlw_instance(r,"IDBDatabase");
    connection *c = connect_db(r,db,factory->loop,factory->path);
    if (!c) {
        rlw_release(r,db);
        return RLW_UNDEFINED;
    }
    rlw_val names = rlw_instance(r,"DOMStringList");
    rlw_set(r,names,"\001db",rlw_get(r,db,"\001db"));
    rlw_set(r,names,"name",rlw_retain(r,a[0]));
    rlw_set(r,names,"contains",rlw_function(r,contains,NULL));
    rlw_set(r,db,"objectStoreNames",names);
    rlw_set(r,db,"name",rlw_retain(r,a[0]));
    rlw_set(r,db,"version",n>1 ? rlw_retain(r,a[1]) : rlw_number(r,1));
    rlw_set(r,db,"createObjectStore",rlw_function(r,create_store,NULL));
    rlw_set(r,db,"transaction",rlw_function(r,transaction,NULL));
    rlw_val req = target(r,"IDBOpenDBRequest");
    rlw_set(r,req,"\001dbobj",db);
    schedule(c,req,open_task);
    return req;
}

rlw_val rlw_idb_new(rlw_loop *loop, const char *file)
{
    rlw_realm *r = rlw_loop_realm(loop);
    rlw_val obj = rlw_instance(r,"IDBFactory");
    connection *c = connect_db(r,obj,loop,file);
    const char schema[] = "CREATE TABLE IF NOT EXISTS databases(db TEXT PRIMARY KEY,version INTEGER);"
        "CREATE TABLE IF NOT EXISTS stores(db TEXT,store TEXT,PRIMARY KEY(db,store));"
        "CREATE TABLE IF NOT EXISTS records(db TEXT,store TEXT,key TEXT,value BLOB,PRIMARY KEY(db,store,key));";
    if (!c || sqlite3_exec(c->sql,schema,NULL,NULL,NULL)!=SQLITE_OK) {
        rlw_release(r,obj);
        return RLW_UNDEFINED;
    }
    rlw_set(r,obj,"open",rlw_function(r,open_db,NULL));
    return obj;
}
