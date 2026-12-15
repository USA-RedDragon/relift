#include <assert.h>
#include <curl/curl.h>
#include <sqlite3.h>
#include <stdio.h>
#include <string.h>

int main(void)
{
    assert(!strcmp(sqlite3_libversion(),"3.55.0"));
    assert(sqlite3_compileoption_used("OMIT_LOAD_EXTENSION"));
    assert(!curl_global_init(CURL_GLOBAL_DEFAULT));
    const curl_version_info_data *v = curl_version_info(CURLVERSION_NOW);
    assert(!strcmp(v->version,"8.24.0"));
    assert(v->ssl_version && strstr(v->ssl_version,"mbedTLS/3.6.8"));
    printf("sqlite %s, curl %s, %s\n",sqlite3_libversion(),v->version,v->ssl_version);
    curl_global_cleanup();
}
